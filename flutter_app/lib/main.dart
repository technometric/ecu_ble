import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:file_picker/file_picker.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/material.dart';
import 'package:flutter_blue_plus/flutter_blue_plus.dart';

import 'ble_link.dart';

const ecuDebug = bool.fromEnvironment('ECU_DEBUG', defaultValue: kDebugMode);
const hardcodedBleId = '02:71:9A:46:83:42';
const appTitle = 'ECUPRO';
const interfaceLabel = 'NX';
const maxFirmwareSize = 0x1b0000;
const legacyFirmwareChunkSize = 256;
const fastFirmwareChunkSize = 1024;
const fastFirmwareBatchSize = 64 * 1024;

void main() {
  runApp(const EcuproApp());
}

int crc32(Uint8List bytes) {
  var c = 0xffffffff;
  for (final b in bytes) {
    c ^= b;
    for (var i = 0; i < 8; i++) {
      c = (c >>> 1) ^ ((c & 1) != 0 ? 0xedb88320 : 0);
    }
  }
  return (c ^ 0xffffffff) & 0xffffffff;
}

class EcuproApp extends StatelessWidget {
  const EcuproApp({super.key});

  @override
  Widget build(BuildContext context) {
    return MaterialApp(
      debugShowCheckedModeBanner: false,
      title: appTitle,
      theme: ThemeData(
        useMaterial3: true,
        scaffoldBackgroundColor: const Color(0xFFF5F5F8),
        colorScheme: ColorScheme.fromSeed(
          seedColor: const Color(0xFF3BC3C8),
          brightness: Brightness.light,
        ),
        textTheme: Theme.of(context).textTheme.apply(
          bodyColor: const Color(0xFF202631),
          displayColor: const Color(0xFF202631),
        ),
      ),
      home: const EcuproShell(),
    );
  }
}

class EcuproShell extends StatefulWidget {
  const EcuproShell({super.key});

  @override
  State<EcuproShell> createState() => _EcuproShellState();
}

class _EcuproShellState extends State<EcuproShell> {
  final link = BleLink();
  final updates = ValueNotifier<int>(0);
  @override
  void setState(VoidCallback fn) {
    super.setState(fn);
    updates.value++;
  }

  final bus = StreamController<Map<String, dynamic>>.broadcast(sync: true);
  final logs = <String>[];
  final dtcs = <Map<String, dynamic>>[];

  StreamSubscription? sub;
  Timer? reconnectTimer;

  bool autoConnect = true;
  bool connected = false;
  bool busy = false;
  bool streaming = false;
  Uint8List? fwBytes;
  String fwFilename = '';
  String fwMessage = 'Pilih file firmware dari penyimpanan HP.';
  double fwProgress = 0;
  bool fwUpdating = false;
  bool fwRejected = false;
  String? fwExpectedSlot, fwTargetId;

  String status = 'Menunggu interface';
  Map<String, dynamic> device = {};
  Map<String, dynamic> ecu = {};
  Map<String, dynamic> live = {};

  @override
  void initState() {
    super.initState();
    sub = link.lines.stream.listen((raw) {
      try {
        final m = Map<String, dynamic>.from(jsonDecode(raw) as Map);
        if (!mounted) return;
        setState(() {
          switch (m['type']) {
            case 'fw_result':
              if (m['ok'] == false && fwExpectedSlot != null) {
                fwRejected = true;
                fwExpectedSlot = null;
                fwTargetId = null;
              }
              break;
            case 'device_id':
              device = m;
              break;
            case 'detect_result':
              ecu = m;
              break;
            case 'live_data':
            case 'diag_sensor':
              live = m;
              break;
            case 'diag_dtc_start':
              dtcs.clear();
              break;
            case 'diag_dtc_item':
              dtcs.add(m);
              break;
            case 'diag_dtc_end':
              break;
            case 'transport_closed':
              connected = false;
              ecu = {};
              device = {};
              streaming = false;
              live = {};
              status = 'Interface terputus';
              break;
          }
          if (ecuDebug &&
              m['type'] != 'live_data' &&
              m['type'] != 'diag_sensor') {
            logs.insert(0, jsonEncode(m));
            if (logs.length > 200) logs.removeLast();
          }
        });
        bus.add(m);
        if (m['type'] == 'transport_closed') {
          scheduleReconnect();
        }
      } catch (e) {
        debugNote('RX decode: $e');
      }
    }, onError: (Object e) => debugNote('BLE stream: $e'));

    WidgetsBinding.instance.addPostFrameCallback((_) {
      if (mounted) {
        runBusy(connectDirect);
      }
    });
  }

  void note(String s) {
    if (!mounted) return;
    setState(() {
      status = s;
      if (ecuDebug) {
        logs.insert(0, s);
        if (logs.length > 200) logs.removeLast();
      }
    });
  }

  void debugNote(String s) {
    if (!ecuDebug || !mounted) return;
    setState(() {
      logs.insert(0, s);
      if (logs.length > 200) logs.removeLast();
    });
  }

  Future<void> runBusy(Future<void> Function() action) async {
    if (busy) return;
    setState(() => busy = true);
    try {
      await action();
    } catch (e) {
      debugNote('ERR: $e');
      note('Operasi gagal. Coba lagi.');
    } finally {
      if (mounted) setState(() => busy = false);
    }
  }

  Future<void> send(
    String name, [
    Map<String, dynamic> fields = const {},
  ]) async {
    await link.send(
      jsonEncode({'type': 'cmd', 'name': name, ...fields}) + '\n',
    );
  }

  Future<Map<String, dynamic>> ask(
    String cmd,
    String type, {
    Map<String, dynamic> fields = const {},
    List<Map<String, dynamic>>? frames,
    Duration timeout = const Duration(seconds: 15),
  }) async {
    final response = Completer<Map<String, dynamic>>();
    final listener = bus.stream.listen((m) {
      if (!response.isCompleted &&
          (m['type'] == type ||
              m['type'] == 'transport_closed' ||
              (cmd.startsWith('fw_') &&
                  m['type'] == 'fw_result' &&
                  m['ok'] == false) ||
              (m['type'] == 'error' && m['cmd'] == cmd))) {
        response.complete(m);
      }
    });
    final timer = Timer(timeout, () {
      if (!response.isCompleted) {
        response.completeError(TimeoutException(cmd));
      }
    });
    try {
      final transmission = frames == null
          ? send(cmd, fields)
          : () async {
              try {
                for (final frame in frames) {
                  if (response.isCompleted) break;
                  await send(cmd, frame);
                }
              } catch (error, stack) {
                if (!response.isCompleted) response.completeError(error, stack);
                rethrow;
              }
            }();
      final pair = await Future.wait<dynamic>([
        response.future,
        transmission,
      ], eagerError: frames == null);
      final m = pair[0] as Map<String, dynamic>;
      if (m['type'] != type || m['ok'] == false || m['success'] == false) {
        final message = '${m['error'] ?? m['message'] ?? m['type']}';
        if (m['type'] == 'transport_closed') {
          throw StateError('Koneksi antarmuka terputus.');
        }
        if (cmd.startsWith('fw_')) {
          if (message.startsWith('ESP_')) {
            throw StateError('Antarmuka gagal memproses file firmware.');
          }
          if (message == 'Bukan application BIN untuk tipe chip ini') {
            throw StateError('File firmware tidak cocok dengan antarmuka ini.');
          }
        }
        throw StateError(message);
      }
      return m;
    } finally {
      timer.cancel();
      await listener.cancel();
    }
  }

  Future<Map<String, dynamic>> identify(BluetoothDevice d) async {
    await link.connect(d, timeout: const Duration(seconds: 8));
    final id = await ask(
      'get_device_id',
      'device_id',
      timeout: const Duration(seconds: 5),
    );
    if (id['protocol'] != 'ecupro-direct/1') {
      throw StateError('Firmware tidak sesuai');
    }
    return id;
  }

  void scheduleReconnect() {
    if (!autoConnect || connected || !mounted) return;
    reconnectTimer?.cancel();
    reconnectTimer = Timer(const Duration(seconds: 4), () async {
      if (!mounted || connected || !autoConnect) return;
      if (busy) {
        scheduleReconnect();
        return;
      }
      await runBusy(connectDirect);
      if (!connected) scheduleReconnect();
    });
  }

  Future<void> connectDirect() async {
    if (connected) return;
    autoConnect = true;
    try {
      await link.prepare();
      note('Menghubungkan interface...');
      final id = await identify(BluetoothDevice.fromId(hardcodedBleId));
      if (!mounted || link.writer == null)
        throw StateError('Interface offline');
      reconnectTimer?.cancel();
      setState(() {
        connected = true;
        device = id;
        ecu = {};
        live = {};
      });
      note('Interface terhubung otomatis');
      if (fwExpectedSlot != null && mounted) {
        final sameDevice = id['id'] == fwTargetId;
        final slotMatches = id['runningSlot'] == fwExpectedSlot;
        setState(() {
          fwMessage = sameDevice && slotMatches
              ? 'Slot baru aktif. Firmware ${id['version'] ?? '—'} terhubung.'
              : 'Slot baru belum terkonfirmasi. Periksa versi firmware; jangan ulangi otomatis.';
          fwExpectedSlot = null;
          fwTargetId = null;
        });
      }
    } catch (e) {
      await link.close();
      debugNote('Connect: $e');
      note('Menunggu interface...');
      scheduleReconnect();
    }
  }

  Future<void> info() async {
    await stopLive();
    if (!mounted) return;
    setState(() {
      ecu = {};
    });
    try {
      await ask('info', 'detect_result', timeout: const Duration(seconds: 20));
      note('INFO selesai');
    } catch (_) {
      note(
        connected
            ? 'ECU tidak merespons. Interface tetap terhubung.'
            : 'Interface tidak terhubung',
      );
    }
  }

  Future<void> startLive() async {
    await send('diag_sensor_start', {'interval': 250});
    if (!mounted) return;
    setState(() => streaming = true);
    note('Live data aktif');
  }

  Future<void> stopLive() async {
    if (!streaming) return;
    try {
      await send('diag_sensor_stop');
      await send('live_stop');
    } catch (_) {}
    if (!mounted) return;
    setState(() => streaming = false);
  }

  Future<void> readDtc() async {
    dtcs.clear();
    await stopLive();
    try {
      await ask('diag_read_dtc', 'diag_dtc_end');
      note('Baca DTC selesai');
    } catch (_) {
      note('Baca DTC gagal');
    }
  }

  Future<void> pickFirmware() async {
    if (fwUpdating || fwExpectedSlot != null) return;
    final result = await FilePicker.platform.pickFiles(
      type: FileType.custom,
      allowedExtensions: ['bin'],
    );
    if (result == null || !mounted) return;
    final file = result.files.single;
    final path = file.path;
    Uint8List? bytes;
    if (path != null && file.size <= maxFirmwareSize) {
      final input = await File(path).open();
      try {
        bytes = await input.read(maxFirmwareSize + 1);
      } finally {
        await input.close();
      }
    }
    if (!mounted) return;
    if (bytes == null ||
        bytes.length < 256 ||
        bytes.length > maxFirmwareSize ||
        bytes[0] != 0xe9 ||
        bytes[1] == 0 ||
        bytes[1] > 16 ||
        bytes[32] != 0x32 ||
        bytes[33] != 0x54 ||
        bytes[34] != 0xcd ||
        bytes[35] != 0xab) {
      setState(() {
        fwBytes = null;
        fwFilename = '';
        fwProgress = 0;
        fwMessage = 'File BIN ini bukan firmware antarmuka yang valid.';
      });
      return;
    }
    setState(() {
      fwBytes = bytes;
      fwFilename = file.name;
      fwProgress = 0;
      fwMessage = 'File dipilih. Pastikan firmware sesuai dengan antarmuka NX.';
    });
  }

  Future<void> updateFirmware() async {
    final bytes = fwBytes;
    if (bytes == null ||
        !connected ||
        device['localUpdate'] != true ||
        fwUpdating ||
        fwExpectedSlot != null)
      return;
    final chip = bytes[12] | (bytes[13] << 8);
    if (chip != device['chipCode'] ||
        bytes.length > (device['updateMaxSize'] as num? ?? 0)) {
      setState(() => fwMessage = 'File firmware atau ukurannya tidak cocok.');
      return;
    }
    final confirmed = await showDialog<bool>(
      context: context,
      builder: (c) => AlertDialog(
        title: const Text('Update firmware interface'),
        content: Text(
          'File: $fwFilename\nTarget: $interfaceLabel\n\nLepaskan ECU, gunakan suplai stabil. Tahan tombol BOOT pada interface selama minimal 2 detik, lalu lepaskan. Jangan menekan RESET. Setelah itu tekan MULAI dalam 60 detik.',
        ),
        actions: [
          TextButton(
            onPressed: () => Navigator.pop(c, false),
            child: const Text('Batal'),
          ),
          FilledButton(
            onPressed: () => Navigator.pop(c, true),
            child: const Text('MULAI'),
          ),
        ],
      ),
    );
    if (confirmed != true || !mounted || !connected) return;
    final target = device['id'];
    bool started = false, finishing = false, fastConnection = false;
    setState(() {
      fwUpdating = true;
      fwRejected = false;
      fwProgress = 0;
      fwMessage = 'Memeriksa kesiapan interface...';
    });
    try {
      await stopLive();
      final check = await ask('fw_status', 'fw_status');
      if (check['armed'] != true)
        throw StateError('Tahan tombol BOOT 2 detik lalu lepaskan.');
      if (check['chipCode'] != chip ||
          bytes.length > (check['maxSize'] as num? ?? 0))
        throw StateError('File firmware atau ukurannya tidak cocok.');
      started = true;
      final ready = await ask(
        'fw_start',
        'fw_ready',
        fields: {
          'size': bytes.length,
          'crc32': crc32(bytes),
          'target_id': target,
          'chunkSize': fastFirmwareChunkSize,
          'batchSize': fastFirmwareBatchSize,
        },
        timeout: const Duration(seconds: 45),
      );
      final chunkSize = ready['chunkSize'];
      if (chunkSize is! int ||
          (chunkSize != legacyFirmwareChunkSize &&
              chunkSize != fastFirmwareChunkSize) ||
          ready['slot'] is! String) {
        throw StateError('Respons slot atau ukuran blok tidak valid.');
      }
      final slot = ready['slot'] as String;
      final batchSize = ready['batchSize'] ?? chunkSize;
      if (batchSize is! int ||
          (batchSize != chunkSize &&
              (chunkSize != fastFirmwareChunkSize ||
                  batchSize != fastFirmwareBatchSize))) {
        throw StateError('Ukuran batch tidak valid.');
      }
      fastConnection = batchSize == fastFirmwareBatchSize;
      if (fastConnection) await link.setTransferPriority(true);
      var offset = 0;
      var seq = 0;
      while (offset < bytes.length) {
        final batchLimit = offset + batchSize;
        final end = batchLimit < bytes.length ? batchLimit : bytes.length;
        final frames = <Map<String, dynamic>>[];
        while (offset < end) {
          final nextOffset = offset + chunkSize;
          final blockEnd = nextOffset < end ? nextOffset : end;
          frames.add({
            'seq': seq++,
            'data': base64Encode(bytes.sublist(offset, blockEnd)),
          });
          offset = blockEnd;
        }
        final ack = await ask(
          'fw_chunk',
          'fw_ack',
          frames: frames,
          timeout: fastConnection
              ? const Duration(minutes: 3)
              : const Duration(seconds: 20),
        );
        if (ack['seq'] != seq - 1 || ack['received'] != end)
          throw StateError('ACK transfer tidak cocok.');
        if (!mounted) throw StateError('Halaman ditutup.');
        setState(() {
          fwProgress = end / bytes.length;
          fwMessage = 'Mengirim firmware: $end / ${bytes.length} byte';
        });
      }
      finishing = true;
      setState(() {
        fwMessage = 'Memvalidasi firmware...';
        fwExpectedSlot = slot;
        fwTargetId = target.toString();
      });
      final result = await ask(
        'fw_end',
        'fw_result',
        timeout: const Duration(seconds: 45),
      );
      if (result['ok'] != true || result['slot'] != slot)
        throw StateError('Aktivasi belum terkonfirmasi.');
      if (mounted)
        setState(
          () => fwMessage =
              'Firmware diterima. Menunggu restart dan koneksi otomatis...',
        );
    } catch (e) {
      debugNote('Firmware update: $e');
      if (started && !finishing && connected) {
        try {
          await ask(
            'fw_cancel',
            'fw_result',
            timeout: const Duration(seconds: 5),
          );
        } catch (_) {}
      }
      if (mounted)
        setState(
          () => fwMessage = finishing && !fwRejected
              ? 'Hasil aktivasi belum pasti. Tunggu koneksi kembali dan periksa versi; jangan ulangi otomatis.'
              : 'Update gagal: ${e is StateError ? e.message : 'Transfer gagal atau timeout.'}',
        );
    } finally {
      if (fastConnection && connected) await link.setTransferPriority(false);
      if (mounted) {
        setState(() => fwUpdating = false);
        if (!connected) scheduleReconnect();
      }
    }
  }

  String get ecuTitle => (ecu['model'] ?? 'ECU belum terdeteksi').toString();

  @override
  void dispose() {
    autoConnect = false;
    reconnectTimer?.cancel();
    sub?.cancel();
    unawaited(link.dispose());
    bus.close();
    updates.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    return HomePage(
      connected: connected,
      busy: busy,
      device: device,
      ecu: ecu,
      openDiagnostic: () {
        Navigator.push(
          context,
          MaterialPageRoute(
            builder: (_) => AnimatedBuilder(
              animation: updates,
              builder: (_, __) => DiagnosticMenuPage(
                connected: connected,
                status: status,
                onOpenHonda: () {
                  Navigator.push(
                    context,
                    MaterialPageRoute(
                      builder: (_) => AnimatedBuilder(
                        animation: updates,
                        builder: (_, __) => HondaDiagnosticPage(
                          connected: connected,
                          status: status,
                          ecu: ecu,
                          live: live,
                          dtcs: dtcs,
                          streaming: streaming,
                          onInfo: connected && !busy
                              ? () => runBusy(info)
                              : null,
                          onStartLive:
                              connected &&
                                  !busy &&
                                  ecu['success'] == true &&
                                  !streaming
                              ? () => runBusy(startLive)
                              : null,
                          onStopLive: connected && !busy && streaming
                              ? () => runBusy(stopLive)
                              : null,
                          onReadDtc:
                              connected && !busy && ecu['success'] == true
                              ? () => runBusy(readDtc)
                              : null,
                        ),
                      ),
                    ),
                  );
                },
              ),
            ),
          ),
        );
      },
      openUpdate: () {
        Navigator.push(
          context,
          MaterialPageRoute(
            builder: (_) => AnimatedBuilder(
              animation: updates,
              builder: (_, __) => FirmwareUpdatePage(
                connected: connected,
                supported: device['localUpdate'] == true,
                version: '${device['version'] ?? '—'}',
                maxSize: (device['updateMaxSize'] as num? ?? 0).toInt(),
                filename: fwFilename,
                size: fwBytes?.length ?? 0,
                progress: fwProgress,
                message: fwMessage,
                updating: fwUpdating,
                awaitingRestart: fwExpectedSlot != null,
                busy: busy,
                onPick: () => runBusy(pickFirmware),
                onStart: () => runBusy(updateFirmware),
              ),
            ),
          ),
        );
      },
      openAbout: () {
        Navigator.push(
          context,
          MaterialPageRoute(
            builder: (_) => AnimatedBuilder(
              animation: updates,
              builder: (_, __) => AboutPage(
                connected: connected,
                status: status,
                device: device,
                ecu: ecu,
              ),
            ),
          ),
        );
      },
      openPinEcu: () {
        Navigator.push(
          context,
          MaterialPageRoute(builder: (_) => const PinEcuPage()),
        );
      },
    );
  }
}

class FirmwareUpdatePage extends StatelessWidget {
  const FirmwareUpdatePage({
    super.key,
    required this.connected,
    required this.supported,
    required this.version,
    required this.maxSize,
    required this.filename,
    required this.size,
    required this.progress,
    required this.message,
    required this.updating,
    required this.awaitingRestart,
    required this.busy,
    required this.onPick,
    required this.onStart,
  });
  final bool connected, supported, updating, awaitingRestart, busy;
  final String version, filename, message;
  final int maxSize, size;
  final double progress;
  final VoidCallback onPick, onStart;
  @override
  Widget build(BuildContext context) => PopScope(
    canPop: !updating,
    child: Scaffold(
      appBar: AppBar(title: const Text('UPDATE FIRMWARE'), centerTitle: true),
      body: ListView(
        padding: const EdgeInsets.all(16),
        children: [
          _StatusBanner(connected: connected, busy: busy, version: version),
          const SizedBox(height: 14),
          _CardPanel(
            title: 'INFORMASI INTERFACE',
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text('Antarmuka: ${connected ? interfaceLabel : '—'}'),
                Text('Versi: $version'),
                Text('Kapasitas update: ${maxSize ~/ 1024} KiB'),
                if (connected && !supported)
                  const Text(
                    'Firmware lama belum mendukung update lokal. Migrasikan melalui USB dahulu.',
                  ),
              ],
            ),
          ),
          const SizedBox(height: 14),
          _CardPanel(
            title: 'FILE FIRMWARE',
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              children: [
                Text(
                  filename.isEmpty ? 'Belum ada file dipilih' : filename,
                  style: const TextStyle(fontWeight: FontWeight.w600),
                ),
                if (size > 0) Text('$size byte'),
                const SizedBox(height: 12),
                OutlinedButton.icon(
                  onPressed: busy || awaitingRestart ? null : onPick,
                  icon: const Icon(Icons.folder_open),
                  label: const Text('PILIH FILE BIN'),
                ),
                const SizedBox(height: 8),
                FilledButton.icon(
                  onPressed:
                      connected &&
                          supported &&
                          size > 0 &&
                          !busy &&
                          !awaitingRestart
                      ? onStart
                      : null,
                  icon: const Icon(Icons.system_update_alt),
                  label: const Text('UPDATE FIRMWARE'),
                ),
              ],
            ),
          ),
          const SizedBox(height: 14),
          _CardPanel(
            title: 'PROGRESS',
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(
                  '${(progress * 100).toStringAsFixed(0)}% data terkirim',
                  style: const TextStyle(
                    fontSize: 24,
                    fontWeight: FontWeight.w700,
                  ),
                ),
                const SizedBox(height: 10),
                LinearProgressIndicator(value: progress),
                const SizedBox(height: 12),
                Text(message),
                if (awaitingRestart && !updating)
                  const Padding(
                    padding: EdgeInsets.only(top: 10),
                    child: Text(
                      'Jika tidak terhubung kembali, periksa interface melalui USB.',
                    ),
                  ),
              ],
            ),
          ),
          const SizedBox(height: 14),
          const Text(
            'Gunakan file firmware.bin untuk antarmuka NX. File BIN ECU, bootloader, dan image gabungan tidak bisa dipakai. Jaga suplai daya selama update.',
            style: TextStyle(fontSize: 13, height: 1.4),
          ),
        ],
      ),
    ),
  );
}

class HomePage extends StatelessWidget {
  const HomePage({
    super.key,
    required this.connected,
    required this.busy,
    required this.device,
    required this.ecu,
    required this.openDiagnostic,
    required this.openAbout,
    required this.openUpdate,
    required this.openPinEcu,
  });

  final bool connected, busy;
  final Map<String, dynamic> device, ecu;
  final VoidCallback openDiagnostic, openAbout, openPinEcu, openUpdate;

  @override
  Widget build(BuildContext context) {
    final cards = <Widget>[
      HomeFeatureCard(
        title: 'DIAGNOSTIC',
        subtitle: 'Baca DTC dan monitor sensor',
        accent: const Color(0xFFCF505F),
        background: const Color(0xFFFFF1F3),
        icon: Icons.health_and_safety_outlined,
        onTap: openDiagnostic,
      ),
      const HomeFeatureCard(
        title: 'REMAP ECU',
        subtitle: 'Edit map dan limiter',
        accent: Color(0xFF7865DA),
        background: Color(0xFFF4F0FF),
        icon: Icons.two_wheeler_outlined,
      ),
      HomeFeatureCard(
        title: 'UPDATE',
        subtitle: 'Pembaruan firmware',
        accent: const Color(0xFF4F80D5),
        background: const Color(0xFFF0F5FF),
        icon: Icons.system_update_alt_outlined,
        onTap: openUpdate,
      ),
      HomeFeatureCard(
        title: 'ABOUT',
        subtitle: 'Informasi perangkat',
        accent: const Color(0xFFBD802C),
        background: const Color(0xFFFFF7EB),
        icon: Icons.info_outline,
        onTap: openAbout,
      ),
      HomeFeatureCard(
        title: 'PIN ECU',
        subtitle: 'Referensi pin konektor',
        accent: const Color(0xFF31975D),
        background: const Color(0xFFEDFBF2),
        icon: Icons.electrical_services_outlined,
        onTap: openPinEcu,
      ),
      const HomeFeatureCard(
        title: 'IMMO ID',
        subtitle: 'Immobilizer dan smartkey',
        accent: Color(0xFF239C9D),
        background: Color(0xFFECFBFA),
        icon: Icons.key_outlined,
      ),
    ];
    return Scaffold(
      body: SafeArea(
        child: LayoutBuilder(
          builder: (context, constraints) {
            final width = constraints.maxWidth;
            final inset = width < 360 ? 12.0 : 16.0;
            final contentWidth = (width - inset * 2)
                .clamp(0.0, 620.0)
                .toDouble();
            final textScale = MediaQuery.textScalerOf(context).scale(14) / 14;
            // Two columns on normal phones. Large accessibility text or very
            // narrow windows get one column rather than crushed descriptions.
            final columns = contentWidth >= 310 && textScale <= 1.25 ? 2 : 1;
            return SingleChildScrollView(
              padding: EdgeInsets.fromLTRB(inset, 16, inset, 24),
              child: Center(
                child: SizedBox(
                  width: contentWidth,
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.stretch,
                    children: [
                      const Text.rich(
                        TextSpan(
                          style: TextStyle(
                            fontSize: 28,
                            fontWeight: FontWeight.w900,
                            letterSpacing: .4,
                          ),
                          children: [
                            TextSpan(
                              text: 'ECU',
                              style: TextStyle(color: Color(0xFFE84744)),
                            ),
                            TextSpan(
                              text: 'PRO',
                              style: TextStyle(color: Color(0xFF1D2230)),
                            ),
                          ],
                        ),
                      ),
                      const SizedBox(height: 3),
                      const Text(
                        'SMART DIAGNOSTIC TOOL',
                        style: TextStyle(
                          fontSize: 11,
                          fontWeight: FontWeight.w500,
                          letterSpacing: 1.8,
                          color: Color(0xFF4B5563),
                        ),
                      ),
                      const SizedBox(height: 18),
                      _StatusBanner(
                        connected: connected,
                        busy: busy,
                        version: (device['version'] ?? '').toString(),
                      ),
                      const SizedBox(height: 20),
                      const Text(
                        'TOOLS',
                        style: TextStyle(
                          color: Color(0xFF208F91),
                          fontWeight: FontWeight.w800,
                          letterSpacing: 2.5,
                          fontSize: 14,
                        ),
                      ),
                      const SizedBox(height: 2),
                      const Text(
                        'Pilih fungsi yang ingin digunakan',
                        style: TextStyle(
                          color: Color(0xFF374151),
                          fontSize: 13,
                          fontWeight: FontWeight.w500,
                        ),
                      ),
                      const SizedBox(height: 12),
                      for (var i = 0; i < cards.length; i += columns) ...[
                        // Only the six small home cards use intrinsic height.
                        // Both cards in each row stretch to the taller card.
                        IntrinsicHeight(
                          child: Row(
                            crossAxisAlignment: CrossAxisAlignment.stretch,
                            children: [
                              Expanded(child: cards[i]),
                              if (columns == 2) ...[
                                const SizedBox(width: 10),
                                Expanded(child: cards[i + 1]),
                              ],
                            ],
                          ),
                        ),
                        if (i + columns < cards.length)
                          const SizedBox(height: 10),
                      ],
                      if (ecuDebug) ...[
                        const SizedBox(height: 16),
                        Text(
                          'DEBUG: ${ecu['model'] ?? '—'}',
                          style: const TextStyle(
                            fontSize: 11,
                            color: Color(0xFF70757E),
                          ),
                        ),
                      ],
                    ],
                  ),
                ),
              ),
            );
          },
        ),
      ),
    );
  }
}

class _StatusBanner extends StatelessWidget {
  const _StatusBanner({
    required this.connected,
    required this.busy,
    required this.version,
  });
  final bool connected, busy;
  final String version;

  @override
  Widget build(BuildContext context) {
    final color = connected ? const Color(0xFF208F76) : const Color(0xFFAD741E);
    return Container(
      padding: const EdgeInsets.all(12),
      decoration: BoxDecoration(
        gradient: LinearGradient(
          colors: connected
              ? const [Color(0xFFE2F5EF), Color(0xFFF4FAF9)]
              : const [Color(0xFFFFF4E2), Color(0xFFF8F7F4)],
        ),
        borderRadius: BorderRadius.circular(20),
        border: Border.all(color: color.withOpacity(.23)),
      ),
      child: Row(
        children: [
          Container(
            width: 42,
            height: 42,
            decoration: BoxDecoration(
              color: color.withOpacity(.10),
              borderRadius: BorderRadius.circular(13),
            ),
            child: Center(
              child: Container(
                width: 12,
                height: 12,
                decoration: BoxDecoration(color: color, shape: BoxShape.circle),
              ),
            ),
          ),
          const SizedBox(width: 10),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(
                  connected ? 'INTERFACE SIAP' : 'INTERFACE STANDBY',
                  style: TextStyle(
                    color: color,
                    fontSize: 14,
                    fontWeight: FontWeight.w800,
                    letterSpacing: .5,
                  ),
                ),
                const SizedBox(height: 4),
                Text(
                  connected
                      ? 'Perangkat terhubung otomatis'
                      : busy
                      ? 'Menghubungkan perangkat...'
                      : 'Menunggu perangkat menyala',
                  style: const TextStyle(
                    fontSize: 13,
                    height: 1.3,
                    fontWeight: FontWeight.w500,
                    color: Color(0xFF283342),
                  ),
                ),
                if (connected && version.isNotEmpty) ...[
                  const SizedBox(height: 4),
                  Text(
                    'Firmware $version',
                    style: const TextStyle(
                      fontSize: 12,
                      color: Color(0xFF46515F),
                    ),
                  ),
                ],
                if (!connected && busy) ...[
                  const SizedBox(height: 7),
                  LinearProgressIndicator(minHeight: 2, color: color),
                ],
              ],
            ),
          ),
        ],
      ),
    );
  }
}

class HomeFeatureCard extends StatelessWidget {
  const HomeFeatureCard({
    super.key,
    required this.title,
    required this.subtitle,
    required this.accent,
    required this.background,
    required this.icon,
    this.onTap,
  });
  final String title, subtitle;
  final Color accent, background;
  final IconData icon;
  final VoidCallback? onTap;

  @override
  Widget build(BuildContext context) {
    final enabled = onTap != null;
    return Semantics(
      button: true,
      enabled: enabled,
      child: Material(
        color: background,
        shape: RoundedRectangleBorder(
          borderRadius: BorderRadius.circular(18),
          side: BorderSide(color: accent.withOpacity(.28)),
        ),
        clipBehavior: Clip.antiAlias,
        child: InkWell(
          onTap: onTap,
          child: Padding(
            padding: const EdgeInsets.all(11),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              mainAxisAlignment: MainAxisAlignment.spaceBetween,
              children: [
                Text(
                  title,
                  textAlign: TextAlign.center,
                  style: const TextStyle(
                    fontSize: 14,
                    letterSpacing: .2,
                    fontWeight: FontWeight.w700,
                    color: Color(0xFF262B34),
                  ),
                ),
                const SizedBox(height: 10),
                Row(
                  crossAxisAlignment: CrossAxisAlignment.center,
                  children: [
                    // Flex sizing reserves at least twice as much width for
                    // description as for the icon, even on a narrow phone.
                    Flexible(
                      flex: 1,
                      child: Container(
                        constraints: const BoxConstraints(maxWidth: 46),
                        width: double.infinity,
                        child: AspectRatio(
                          aspectRatio: 1,
                          child: DecoratedBox(
                            decoration: BoxDecoration(
                              color: accent.withOpacity(.09),
                              borderRadius: BorderRadius.circular(13),
                              border: Border.all(
                                color: accent.withOpacity(.24),
                              ),
                            ),
                            child: Center(
                              child: FittedBox(
                                fit: BoxFit.scaleDown,
                                child: Padding(
                                  padding: const EdgeInsets.all(6),
                                  child: Icon(
                                    icon,
                                    size: 28,
                                    color: accent.withOpacity(enabled ? 1 : .6),
                                  ),
                                ),
                              ),
                            ),
                          ),
                        ),
                      ),
                    ),
                    const SizedBox(width: 8),
                    Expanded(
                      flex: 2,
                      child: Text(
                        subtitle,
                        style: TextStyle(
                          fontSize: 12.5,
                          height: 1.25,
                          fontWeight: FontWeight.w500,
                          color: enabled
                              ? const Color(0xFF283342)
                              : const Color(0xFF566170),
                        ),
                      ),
                    ),
                  ],
                ),
                const SizedBox(height: 9),
                Row(
                  children: [
                    Container(
                      width: 20,
                      height: 3,
                      decoration: BoxDecoration(
                        color: accent.withOpacity(enabled ? 1 : .45),
                        borderRadius: BorderRadius.circular(8),
                      ),
                    ),
                    const SizedBox(width: 5),
                    Expanded(
                      child: enabled
                          ? const SizedBox.shrink()
                          : const Text(
                              'Segera hadir',
                              textAlign: TextAlign.end,
                              style: TextStyle(
                                fontSize: 11,
                                fontWeight: FontWeight.w500,
                                color: Color(0xFF566170),
                              ),
                            ),
                    ),
                    if (enabled)
                      Icon(
                        Icons.chevron_right_rounded,
                        color: accent,
                        size: 18,
                      ),
                  ],
                ),
              ],
            ),
          ),
        ),
      ),
    );
  }
}

class DiagnosticMenuPage extends StatelessWidget {
  const DiagnosticMenuPage({
    super.key,
    required this.connected,
    required this.status,
    required this.onOpenHonda,
  });

  final bool connected;
  final String status;
  final VoidCallback onOpenHonda;

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      appBar: AppBar(
        centerTitle: true,
        title: const Text(
          'DIAGNOSTIC',
          style: TextStyle(
            color: Color(0xFFE84744),
            letterSpacing: 2,
            fontWeight: FontWeight.w800,
          ),
        ),
      ),
      body: ListView(
        padding: const EdgeInsets.all(16),
        children: [
          BrandCard(
            title: 'HONDA',
            subtitle: 'Diagnostic ECU Honda',
            accent: const Color(0xFFB72D43),
            background: const Color(0xFFFFF0F2),
            logoText: 'HONDA',
            onTap: onOpenHonda,
          ),
          const SizedBox(height: 22),
          const BrandCard(
            title: 'YAMAHA',
            subtitle: 'Diagnostic ECU Yamaha',
            accent: Color(0xFF245DA6),
            background: Color(0xFFF1F6FF),
            logoText: 'YAMAHA',
            enabled: false,
          ),
          const SizedBox(height: 28),
          Text(
            connected ? 'Interface siap • $status' : 'Interface belum siap',
            style: const TextStyle(fontSize: 12, color: Color(0xFF68707B)),
          ),
        ],
      ),
    );
  }
}

class BrandCard extends StatelessWidget {
  const BrandCard({
    super.key,
    required this.title,
    required this.subtitle,
    required this.accent,
    required this.background,
    required this.logoText,
    this.enabled = true,
    this.onTap,
  });

  final String title;
  final String subtitle;
  final Color accent;
  final Color background;
  final String logoText;
  final bool enabled;
  final VoidCallback? onTap;

  @override
  Widget build(BuildContext context) {
    return InkWell(
      borderRadius: BorderRadius.circular(26),
      onTap: enabled ? onTap : null,
      child: Container(
        padding: const EdgeInsets.all(18),
        decoration: BoxDecoration(
          color: background,
          borderRadius: BorderRadius.circular(26),
          border: Border.all(color: accent.withOpacity(0.45), width: 2),
        ),
        child: Row(
          children: [
            Container(
              width: 58,
              height: 58,
              decoration: BoxDecoration(
                color: Colors.white.withOpacity(0.65),
                borderRadius: BorderRadius.circular(18),
                border: Border.all(color: accent.withOpacity(0.4)),
              ),
              child: Center(
                child: FittedBox(
                  fit: BoxFit.scaleDown,
                  child: Text(
                    logoText,
                    textAlign: TextAlign.center,
                    style: TextStyle(
                      color: accent,
                      fontWeight: FontWeight.w900,
                      fontSize: 12,
                    ),
                  ),
                ),
              ),
            ),
            const SizedBox(width: 12),
            Expanded(
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Text(
                    title,
                    style: TextStyle(
                      color: accent,
                      fontWeight: FontWeight.w800,
                      letterSpacing: 2.5,
                      fontSize: 18,
                    ),
                  ),
                  const SizedBox(height: 6),
                  Text(
                    subtitle,
                    style: TextStyle(
                      color: enabled
                          ? const Color(0xFF454B56)
                          : const Color(0xFF596373),
                      fontSize: 12,
                    ),
                  ),
                  if (!enabled)
                    const Padding(
                      padding: EdgeInsets.only(top: 10),
                      child: Text(
                        'Next fitur',
                        style: TextStyle(
                          fontSize: 11,
                          color: Color(0xFF596373),
                        ),
                      ),
                    ),
                ],
              ),
            ),
            Icon(
              Icons.arrow_forward_ios_rounded,
              color: accent.withOpacity(enabled ? 1 : 0.4),
            ),
          ],
        ),
      ),
    );
  }
}

class HondaDiagnosticPage extends StatelessWidget {
  const HondaDiagnosticPage({
    super.key,
    required this.connected,
    required this.status,
    required this.ecu,
    required this.live,
    required this.dtcs,
    required this.streaming,
    required this.onInfo,
    required this.onStartLive,
    required this.onStopLive,
    required this.onReadDtc,
  });

  final bool connected;
  final String status;
  final Map<String, dynamic> ecu;
  final Map<String, dynamic> live;
  final List<Map<String, dynamic>> dtcs;
  final bool streaming;
  final VoidCallback? onInfo;
  final VoidCallback? onStartLive;
  final VoidCallback? onStopLive;
  final VoidCallback? onReadDtc;

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      appBar: AppBar(title: const Text('Honda Diagnostic'), centerTitle: true),
      body: ListView(
        padding: const EdgeInsets.all(20),
        children: [
          _InfoPanel(
            title: connected ? 'INTERFACE TERHUBUNG' : 'INTERFACE OFFLINE',
            subtitle: status,
            accent: connected
                ? const Color(0xFF147D70)
                : const Color(0xFF996012),
          ),
          const SizedBox(height: 16),
          _CardPanel(
            title: 'ECU INFO',
            child: Text(
              '${ecu['model'] ?? 'Belum ada data ECU'}\n'
              'Part: ${ecu['part'] ?? '—'}\n'
              'ECM ID: ${ecu['rawId'] ?? '—'}\n'
              'Flash Driver: ${ecu['flashDriver'] ?? '—'}\n'
              'Size: ${ecu['sizeKB'] ?? '—'} KB',
              style: const TextStyle(
                fontSize: 14,
                fontWeight: FontWeight.w500,
                height: 1.45,
              ),
            ),
          ),
          const SizedBox(height: 16),
          Wrap(
            spacing: 10,
            runSpacing: 10,
            children: [
              FilledButton(onPressed: onInfo, child: const Text('INFO')),
              FilledButton.tonal(
                onPressed: onStartLive,
                child: const Text('LIVE SENSOR'),
              ),
              OutlinedButton(onPressed: onStopLive, child: const Text('STOP')),
              OutlinedButton(
                onPressed: onReadDtc,
                child: const Text('READ DTC'),
              ),
            ],
          ),
          const SizedBox(height: 18),
          _CardPanel(
            title: 'LIVE DATA',
            child: Wrap(
              spacing: 10,
              runSpacing: 10,
              children: [
                for (final key in ['rpm', 'tps', 'ect', 'iat', 'map', 'batt'])
                  _ValueChip(
                    label: key.toUpperCase(),
                    value: '${live[key] ?? '—'}',
                  ),
                _ValueChip(label: 'STATUS', value: streaming ? 'LIVE' : 'STOP'),
              ],
            ),
          ),
          const SizedBox(height: 16),
          _CardPanel(
            title: 'DTC',
            child: dtcs.isEmpty
                ? const Text(
                    'Belum ada data DTC',
                    style: TextStyle(fontWeight: FontWeight.w500),
                  )
                : Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      for (final d in dtcs)
                        Padding(
                          padding: const EdgeInsets.only(bottom: 6),
                          child: Text(
                            '${d['code'] ?? 'DTC'} - ${d['desc'] ?? d['description'] ?? ''}',
                            style: const TextStyle(fontWeight: FontWeight.w500),
                          ),
                        ),
                    ],
                  ),
          ),
        ],
      ),
    );
  }
}

class AboutPage extends StatelessWidget {
  const AboutPage({
    super.key,
    required this.connected,
    required this.status,
    required this.device,
    required this.ecu,
  });

  final bool connected;
  final String status;
  final Map<String, dynamic> device;
  final Map<String, dynamic> ecu;

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      appBar: AppBar(title: const Text('About ECUPRO'), centerTitle: true),
      body: ListView(
        padding: const EdgeInsets.all(20),
        children: [
          _InfoPanel(
            title: connected ? 'DEVICE READY' : 'DEVICE STANDBY',
            subtitle: status,
            accent: connected
                ? const Color(0xFF147D70)
                : const Color(0xFF996012),
          ),
          const SizedBox(height: 16),
          _CardPanel(
            title: 'APP INFO',
            child: const Text(
              'Nama aplikasi: ECUPRO\n'
              'Antarmuka: $interfaceLabel\n'
              'Koneksi: Otomatis\n'
              'Fitur aktif: Diagnostic, About, PIN ECU',
              style: TextStyle(
                fontSize: 14,
                fontWeight: FontWeight.w500,
                height: 1.45,
              ),
            ),
          ),
          const SizedBox(height: 16),
          _CardPanel(
            title: 'FIRMWARE INFO',
            child: Text(
              'Firmware: ${device['version'] ?? '—'}\n'
              'Connected: ${connected ? 'YES' : 'NO'}',
              style: const TextStyle(
                fontSize: 14,
                fontWeight: FontWeight.w500,
                height: 1.45,
              ),
            ),
          ),
          const SizedBox(height: 16),
          _CardPanel(
            title: 'ECU LAST INFO',
            child: Text(
              'Model: ${ecu['model'] ?? '—'}\n'
              'Part: ${ecu['part'] ?? '—'}\n'
              'ECM ID: ${ecu['rawId'] ?? '—'}',
              style: const TextStyle(
                fontSize: 14,
                fontWeight: FontWeight.w500,
                height: 1.45,
              ),
            ),
          ),
        ],
      ),
    );
  }
}

// PIN ECU V0.8: independent Flutter UI; reference data recovered from
// FLASHPRO.apk classes2.dex, PinEcuPageKt.HondaPinPage / YamahaPinPage.
// These references have NOT been verified against manufacturer service manuals.
class PinEcuPage extends StatelessWidget {
  const PinEcuPage({super.key});

  @override
  Widget build(BuildContext context) => Scaffold(
    backgroundColor: const Color(0xFFF4F5F9),
    appBar: _PinHeader(title: 'PIN ECU'),
    body: ListView(
      padding: const EdgeInsets.fromLTRB(16, 18, 16, 24),
      children: [
        const Text('PILIH MEREK', style: _pinCaption),
        const SizedBox(height: 14),
        for (final honda in [true, false]) ...[
          _PinSurface(
            child: InkWell(
              borderRadius: BorderRadius.circular(20),
              onTap: () => Navigator.of(context).push(
                MaterialPageRoute(builder: (_) => _PinBrandPage(honda: honda)),
              ),
              child: Padding(
                padding: const EdgeInsets.all(16),
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    _PinDash(color: honda ? _pinHonda : _pinYamaha),
                    const SizedBox(height: 12),
                    Text(
                      honda ? 'HONDA' : 'YAMAHA',
                      style: const TextStyle(
                        fontSize: 20,
                        fontWeight: FontWeight.w800,
                        color: Color(0xFF172032),
                      ),
                    ),
                    const SizedBox(height: 6),
                    Text(
                      honda
                          ? 'Referensi pin ECM Honda'
                          : 'Referensi pin ECU Yamaha',
                      style: _pinBody,
                    ),
                    const SizedBox(height: 4),
                    Text(
                      '${(honda ? _hondaPins : _yamahaPins).length} tipe konektor ${honda ? 'ECM' : 'ECU'} tersedia',
                      style: _pinBody.copyWith(
                        fontSize: 12,
                        color: const Color(0xFF46515F),
                      ),
                    ),
                    const SizedBox(height: 14),
                    Text(
                      'LIHAT REFERENSI  ›',
                      style: _pinCaption.copyWith(
                        color: honda ? _pinHonda : _pinYamaha,
                        fontWeight: FontWeight.w700,
                      ),
                    ),
                  ],
                ),
              ),
            ),
          ),
          const SizedBox(height: 14),
        ],
      ],
    ),
  );
}

const _pinHonda = Color(0xFFCC383C);
const _pinYamaha = Color(0xFF2566AD);
const _pinCaption = TextStyle(
  fontSize: 12,
  fontWeight: FontWeight.w700,
  letterSpacing: .9,
  color: Color(0xFF46515F),
);
const _pinBody = TextStyle(
  fontSize: 14,
  fontWeight: FontWeight.w500,
  height: 1.35,
  color: Color(0xFF283342),
);
const _pinColors = <String, Color>{
  '12V': Color(0xFFE33439),
  '12V B+': Color(0xFFE33439),
  '12V IGP': Color(0xFFFF646D),
  'GND': Color(0xFF191C20),
  'K-Line': Color(0xFFFFD000),
  'CAN-H': Color(0xFF1678DF),
  'CAN-L': Color(0xFF9EA4A9),
  'IMMO': Color(0xFF159A61),
};

class _PinHeader extends StatelessWidget implements PreferredSizeWidget {
  const _PinHeader({required this.title});
  final String title;
  @override
  Size get preferredSize => const Size.fromHeight(76);
  @override
  Widget build(BuildContext context) => AppBar(
    backgroundColor: const Color(0xFF151D2D),
    foregroundColor: Colors.white,
    surfaceTintColor: Colors.transparent,
    toolbarHeight: 76,
    elevation: 0,
    titleSpacing: 4,
    leading: Padding(
      padding: const EdgeInsets.all(8),
      child: IconButton(
        tooltip: 'Kembali',
        onPressed: () => Navigator.of(context).maybePop(),
        icon: const Icon(Icons.chevron_left_rounded, size: 29),
      ),
    ),
    title: Column(
      crossAxisAlignment: CrossAxisAlignment.start,
      mainAxisSize: MainAxisSize.min,
      children: [
        Text(
          title,
          maxLines: 1,
          overflow: TextOverflow.ellipsis,
          style: const TextStyle(
            fontWeight: FontWeight.w800,
            fontSize: 19,
            letterSpacing: 1.7,
          ),
        ),
        const SizedBox(height: 3),
        const Text(
          'REFERENSI KONEKTOR',
          maxLines: 1,
          overflow: TextOverflow.ellipsis,
          style: TextStyle(
            color: Color(0xFFD1D9E6),
            fontSize: 11,
            fontWeight: FontWeight.w500,
            letterSpacing: .8,
          ),
        ),
      ],
    ),
  );
}

class _PinSurface extends StatelessWidget {
  const _PinSurface({required this.child});
  final Widget child;
  @override
  Widget build(BuildContext context) => Material(
    color: Colors.white,
    shape: RoundedRectangleBorder(
      borderRadius: BorderRadius.circular(20),
      side: const BorderSide(color: Color(0xFFE1E4E9)),
    ),
    clipBehavior: Clip.antiAlias,
    child: child,
  );
}

class _PinDash extends StatelessWidget {
  const _PinDash({required this.color});
  final Color color;
  @override
  Widget build(BuildContext context) => Container(
    width: 38,
    height: 4,
    decoration: BoxDecoration(
      color: color,
      borderRadius: BorderRadius.circular(8),
    ),
  );
}

class _PinProfile {
  const _PinProfile(
    this.title,
    this.total,
    this.columns,
    this.reversed,
    this.alpha,
    this.pins,
    this.models,
  );
  final String title;
  final int total, columns;
  final bool reversed, alpha;
  final Map<String, List<int>> pins;
  final List<String> models;
  String label(int n) => alpha ? 'A$n' : '$n';
  Color color(int n) {
    for (final e in pins.entries) {
      if (e.value.contains(n)) return _pinColors[e.key]!;
    }
    return const Color(0xFFCFD5DA);
  }
}

class _PinBrandPage extends StatelessWidget {
  const _PinBrandPage({required this.honda});
  final bool honda;
  @override
  Widget build(BuildContext context) {
    final profiles = honda ? _hondaPins : _yamahaPins;
    final accent = honda ? _pinHonda : _pinYamaha;
    final legend = honda
        ? ['12V', 'GND', 'K-Line']
        : ['12V B+', '12V IGP', 'GND', 'K-Line', 'CAN-H', 'CAN-L', 'IMMO'];
    return Scaffold(
      backgroundColor: const Color(0xFFF4F5F9),
      appBar: _PinHeader(title: honda ? 'HONDA PIN ECM' : 'YAMAHA PIN ECU'),
      body: ListView.separated(
        padding: const EdgeInsets.fromLTRB(16, 16, 16, 24),
        itemCount: profiles.length + 1,
        separatorBuilder: (_, __) => const SizedBox(height: 14),
        itemBuilder: (context, index) {
          if (index != 0)
            return _PinProfileCard(
              profile: profiles[index - 1],
              accent: accent,
            );
          return _PinSurface(
            child: Padding(
              padding: const EdgeInsets.all(15),
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  const Text('KETERANGAN PIN', style: _pinCaption),
                  const SizedBox(height: 12),
                  Wrap(
                    spacing: 13,
                    runSpacing: 9,
                    children: [
                      for (final role in legend) _PinLegend(role: role),
                    ],
                  ),
                  const SizedBox(height: 12),
                  const Divider(height: 1),
                  const SizedBox(height: 10),
                  const Text(
                    'Cocokkan kode ECU, orientasi konektor dan pin dengan manual servis sebelum memberi tegangan 12V. Referensi belum diverifikasi.',
                    style: TextStyle(
                      fontSize: 12,
                      fontWeight: FontWeight.w500,
                      height: 1.4,
                      color: Color(0xFF46515F),
                    ),
                  ),
                ],
              ),
            ),
          );
        },
      ),
    );
  }
}

class _PinLegend extends StatelessWidget {
  const _PinLegend({required this.role, this.pin});
  final String role;
  final String? pin;
  @override
  Widget build(BuildContext context) => Row(
    mainAxisSize: MainAxisSize.min,
    children: [
      Container(
        width: pin == null ? 20 : 9,
        height: pin == null ? 4 : 9,
        decoration: BoxDecoration(
          color: _pinColors[role],
          borderRadius: BorderRadius.circular(3),
        ),
      ),
      const SizedBox(width: 5),
      Text(
        pin == null ? role.toUpperCase() : '$role: $pin',
        style: _pinBody.copyWith(fontSize: 13),
      ),
    ],
  );
}

class _PinProfileCard extends StatelessWidget {
  const _PinProfileCard({required this.profile, required this.accent});
  final _PinProfile profile;
  final Color accent;
  @override
  Widget build(BuildContext context) => _PinSurface(
    child: Padding(
      padding: const EdgeInsets.all(15),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Text(
            profile.title,
            style: TextStyle(
              color: accent,
              fontSize: 15,
              letterSpacing: .25,
              fontWeight: FontWeight.w700,
              height: 1.35,
            ),
          ),
          const SizedBox(height: 12),
          const Divider(height: 1),
          const SizedBox(height: 12),
          _PinConnectorGrid(profile: profile),
          const SizedBox(height: 12),
          Wrap(
            spacing: 10,
            runSpacing: 8,
            children: [
              for (final role in _pinColors.keys)
                for (final n in profile.pins[role] ?? const <int>[])
                  _PinLegend(
                    role: role,
                    pin: profile.alpha ? profile.label(n) : 'Pin $n',
                  ),
            ],
          ),
          if (profile.models.isNotEmpty) ...[
            const SizedBox(height: 12),
            const Divider(height: 1),
            const SizedBox(height: 10),
            Wrap(
              spacing: 6,
              runSpacing: 6,
              children: [
                for (final model in profile.models)
                  Container(
                    padding: const EdgeInsets.symmetric(
                      horizontal: 8,
                      vertical: 4,
                    ),
                    decoration: BoxDecoration(
                      color: accent.withOpacity(.07),
                      borderRadius: BorderRadius.circular(7),
                    ),
                    child: Text(model, style: _pinBody.copyWith(fontSize: 13)),
                  ),
              ],
            ),
          ],
        ],
      ),
    ),
  );
}

class _PinConnectorGrid extends StatelessWidget {
  const _PinConnectorGrid({required this.profile});
  final _PinProfile profile;
  @override
  Widget build(BuildContext context) => LayoutBuilder(
    builder: (context, constraints) {
      // Keep actual column order. On exceptionally narrow screens, scroll only
      // the connector drawing rather than wrapping or renumbering its pins.
      const gap = 2.0;
      final scale = MediaQuery.textScalerOf(context).scale(12) / 12;
      final minCell = (profile.alpha ? 29.0 : 21.0) * scale.clamp(1.0, 2.0);
      final minWidth = minCell * profile.columns + gap * (profile.columns - 1);
      final scroll = minWidth > constraints.maxWidth;
      final width = scroll ? minWidth : constraints.maxWidth;
      final cell = ((width - gap * (profile.columns - 1)) / profile.columns)
          .clamp(1.0, 44.0)
          .toDouble();
      final height = cell.clamp(26.0, 44.0).toDouble();
      final rows = <Widget>[];
      for (var start = 1; start <= profile.total; start += profile.columns) {
        final numbers = <int>[
          for (
            var n = start;
            n < start + profile.columns && n <= profile.total;
            n++
          )
            n,
        ];
        final ordered = profile.reversed ? numbers.reversed.toList() : numbers;
        rows.add(
          Row(
            mainAxisSize: MainAxisSize.min,
            children: [
              for (var i = 0; i < ordered.length; i++) ...[
                if (i != 0) const SizedBox(width: gap),
                _pinCell(ordered[i], cell, height),
              ],
            ],
          ),
        );
        if (start + profile.columns <= profile.total)
          rows.add(const SizedBox(height: gap));
      }
      final grid = Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: rows,
      );
      if (!scroll) return grid;
      return Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          SingleChildScrollView(scrollDirection: Axis.horizontal, child: grid),
          const SizedBox(height: 6),
          const Text(
            'Geser diagram ke samping untuk melihat semua pin.',
            style: TextStyle(fontSize: 12, color: Color(0xFF46515F)),
          ),
        ],
      );
    },
  );

  Widget _pinCell(int n, double width, double height) {
    final color = profile.color(n);
    // Select the higher-contrast black/white foreground for every pin.
    final fg = color.computeLuminance() < .179
        ? Colors.white
        : const Color(0xFF101010);
    final roles = profile.pins.entries
        .where((e) => e.value.contains(n))
        .map((e) => e.key)
        .join(', ');
    return Semantics(
      label: 'Pin ${profile.label(n)}${roles.isEmpty ? '' : ', $roles'}',
      child: Container(
        width: width,
        height: height,
        decoration: BoxDecoration(
          color: color,
          borderRadius: BorderRadius.circular(4),
        ),
        alignment: Alignment.center,
        padding: const EdgeInsets.all(2),
        child: FittedBox(
          fit: BoxFit.scaleDown,
          child: Text(
            profile.label(n),
            style: TextStyle(
              fontSize: 12,
              fontWeight: FontWeight.w700,
              color: fg,
            ),
          ),
        ),
      ),
    );
  }
}

const _hondaPins = <_PinProfile>[
  _PinProfile(
    "39 PIN — VARIO 125/160",
    39,
    13,
    false,
    false,
    {
      "12V": [6],
      "GND": [4],
      "K-Line": [18],
    },
    ["K2VG-N32", "K2VG-N42", "K2VG-N11", "K2SA-N01", "K2SA-N02"],
  ),
  _PinProfile(
    "33 PIN — ALL KEIHIN TIPE 1",
    33,
    11,
    false,
    false,
    {
      "12V": [1],
      "GND": [2],
      "K-Line": [30],
    },
    [
      "REVO FI",
      "BLADE FI",
      "BEAT FI",
      "VARIO 110 FI",
      "SUPRA X 125 FI",
      "VERSA FI",
      "CRF",
      "CB150R",
      "MEGA PRO FI",
    ],
  ),
  _PinProfile(
    "39 PIN — BEAT NEW K1A / GENIO K0J",
    39,
    13,
    false,
    false,
    {
      "12V": [10],
      "GND": [27],
      "K-Line": [37],
    },
    [
      "K1AA-N01",
      "K1AA-N02",
      "K1AA-N03",
      "K1AA-N13",
      "K0J-N01",
      "K0J-N71",
      "K0J-N11",
      "K0J-N61",
    ],
  ),
  _PinProfile(
    "33 PIN — SHINDENGEN PCX/ADV 150",
    33,
    11,
    false,
    false,
    {
      "12V": [32],
      "GND": [17],
      "K-Line": [28],
    },
    ["PCX 150", "ADV 150"],
  ),
  _PinProfile(
    "39 PIN — SCOOPY / PCX / ADV 160",
    39,
    13,
    false,
    false,
    {
      "12V": [10],
      "GND": [14],
      "K-Line": [37],
    },
    [
      "K2F-N11",
      "K2F-N91",
      "K2F-N81",
      "K2F-NC1",
      "K1ZG-N21",
      "K1ZG-N41",
      "K1ZG-N31",
      "K1ZG-N51",
      "K0W-NA1",
    ],
  ),
  _PinProfile(
    "33 PIN — KEIHIN TIPE 2",
    33,
    11,
    false,
    false,
    {
      "12V": [8],
      "GND": [4],
      "K-Line": [31],
    },
    [
      "BEAT Device K25G-601",
      "BEAT Device K25G-611",
      "BEAT Device K81A-N02",
      "BEAT STREET K81A-N52",
      "BEAT Device K81A-N12",
      "SCOOPY Device K93-N01",
    ],
  ),
  _PinProfile(
    "33 PIN — SHINDENGEN VARIO 125 KZR",
    33,
    11,
    false,
    false,
    {
      "12V": [4],
      "GND": [33],
      "K-Line": [29],
    },
    ["KZRA-601", "KZRA-651", "KZRA-811", "KZRA-B31", "KZRA-B21"],
  ),
  _PinProfile(
    "33 PIN — SHINDENGEN VARIO 125/150 (A)",
    33,
    11,
    false,
    false,
    {
      "12V": [27],
      "GND": [15],
      "K-Line": [14],
    },
    ["K59J-A71", "K60R-B61", "K60R-B71"],
  ),
  _PinProfile(
    "33 PIN — SHINDENGEN VARIO 125/150 (B)",
    33,
    11,
    false,
    false,
    {
      "12V": [27],
      "GND": [15],
      "K-Line": [18],
    },
    [
      "K59A-A01",
      "K59A-A11",
      "K59F-A01",
      "K60K-B21",
      "K60K-B51",
      "K60A-B01",
      "K60A-B11",
    ],
  ),
];

const _yamahaPins = <_PinProfile>[
  _PinProfile(
    "ECU FZ150 / R15V2 / VIXION 2013-2015",
    33,
    11,
    true,
    false,
    {
      "12V B+": [6],
      "K-Line": [26],
      "GND": [7],
    },
    ["2PK0", "2TP0"],
  ),
  _PinProfile(
    "ECU XMAX 300 2021-2025",
    39,
    13,
    true,
    false,
    {
      "12V B+": [18],
      "12V IGP": [15],
      "CAN-H": [17],
      "CAN-L": [29],
      "IMMO": [23],
      "GND": [32],
    },
    ["BJJ1", "BMK1", "BBS1"],
  ),
  _PinProfile(
    "ECU MIO 2018-2022",
    24,
    8,
    false,
    false,
    {
      "12V B+": [13],
      "K-Line": [21],
      "GND": [9, 24],
    },
    ["2PH1", "2PH0"],
  ),
  _PinProfile(
    "ECU TMAX / R3 2015-2017",
    34,
    17,
    true,
    false,
    {
      "12V B+": [15],
      "K-Line": [6],
      "GND": [11],
    },
    ["2PW", "B02", "2MS"],
  ),
  _PinProfile(
    "ECU JANUS 2017-2022",
    33,
    11,
    true,
    false,
    {
      "12V B+": [27],
      "IMMO": [26],
      "GND": [9],
    },
    ["BJ72", "BJ71"],
  ),
  _PinProfile(
    "ECU SIRIUS 2015-2018",
    33,
    11,
    true,
    false,
    {
      "12V B+": [6],
      "K-Line": [26],
      "GND": [7],
    },
    ["1FC0"],
  ),
  _PinProfile(
    "ECU EXCITER / MX KING 150 — 2015-2018",
    33,
    11,
    true,
    false,
    {
      "12V IGP": [29],
      "K-Line": [26],
      "GND": [17],
    },
    ["2ND0", "2PV0"],
  ),
  _PinProfile(
    "ECU EXCITER / MX KING 150 — 2019-2020",
    39,
    13,
    true,
    false,
    {
      "12V B+": [11],
      "12V IGP": [10],
      "K-Line": [7],
      "GND": [9],
    },
    ["2ND2", "2PV1"],
  ),
  _PinProfile(
    "ECU EXCITER / MX KING 155 — 2021-2024",
    48,
    16,
    true,
    false,
    {
      "12V B+": [42],
      "12V IGP": [10],
      "K-Line": [37],
      "IMMO": [27],
      "GND": [38],
    },
    ["B5V0", "B5V1", "BK60", "BNV0"],
  ),
  _PinProfile(
    "ECU NVX / AEROX 2016-2020",
    48,
    16,
    false,
    false,
    {
      "12V B+": [47],
      "12V IGP": [33],
      "IMMO": [40],
      "GND": [7],
    },
    ["B63", "B64", "B65", "BF6", "B6H", "B1T"],
  ),
  _PinProfile(
    "ECU NVX / AEROX / NMAX Y-CONNECT 2021-2025",
    48,
    16,
    false,
    false,
    {
      "12V B+": [47],
      "12V IGP": [33],
      "CAN-H": [16],
      "CAN-L": [32],
      "IMMO": [40],
      "GND": [38],
    },
    ["B6Y", "B9Y", "BAL", "BBP", "BBB", "BBD", "BNN", "BLS", "BTE"],
  ),
  _PinProfile(
    "ECU FREEGO / GRANDE 125 — 2019-2021",
    39,
    13,
    true,
    true,
    {
      "12V B+": [27],
      "K-Line": [36],
      "IMMO": [4],
      "GND": [1],
    },
    ["B8A0", "B8A1", "B4U1"],
  ),
  _PinProfile(
    "ECU GRANDE 125 Y-CONNECT — 2023-2025",
    39,
    13,
    true,
    true,
    {
      "12V B+": [27],
      "CAN-H": [4],
      "CAN-L": [30],
      "IMMO": [37],
      "GND": [1],
    },
    ["BJK1", "BKF1", "BEJ0"],
  ),
  _PinProfile(
    "ECU PG-1 2024",
    33,
    11,
    true,
    false,
    {
      "12V B+": [22],
      "K-Line": [24],
      "GND": [3],
    },
    ["BNS", "BCA", "B6F"],
  ),
  _PinProfile(
    "ECU NMAX / XMAX / R15V3 — 2017-2020",
    48,
    16,
    false,
    false,
    {
      "12V B+": [39],
      "12V IGP": [7],
      "K-Line": [44],
      "IMMO": [22],
      "GND": [43],
    },
    ["B740", "B741", "BV30", "BV40", "2DP1", "2DP0", "BK30"],
  ),
];

class _InfoPanel extends StatelessWidget {
  const _InfoPanel({
    required this.title,
    required this.subtitle,
    required this.accent,
  });

  final String title;
  final String subtitle;
  final Color accent;

  @override
  Widget build(BuildContext context) {
    return Container(
      padding: const EdgeInsets.all(18),
      decoration: BoxDecoration(
        color: Colors.white,
        borderRadius: BorderRadius.circular(22),
        border: Border.all(color: accent.withOpacity(0.35), width: 2),
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Text(
            title,
            style: TextStyle(
              color: accent,
              fontSize: 18,
              letterSpacing: 2,
              fontWeight: FontWeight.w800,
            ),
          ),
          const SizedBox(height: 8),
          Text(
            subtitle,
            style: const TextStyle(fontSize: 14, fontWeight: FontWeight.w500),
          ),
        ],
      ),
    );
  }
}

class _CardPanel extends StatelessWidget {
  const _CardPanel({required this.title, required this.child});

  final String title;
  final Widget child;

  @override
  Widget build(BuildContext context) {
    return Container(
      padding: const EdgeInsets.all(18),
      decoration: BoxDecoration(
        color: Colors.white,
        borderRadius: BorderRadius.circular(22),
        boxShadow: const [
          BoxShadow(
            color: Color(0x12000000),
            blurRadius: 12,
            offset: Offset(0, 4),
          ),
        ],
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Text(
            title,
            style: const TextStyle(
              fontWeight: FontWeight.w800,
              letterSpacing: 2,
            ),
          ),
          const SizedBox(height: 12),
          child,
        ],
      ),
    );
  }
}

class _ValueChip extends StatelessWidget {
  const _ValueChip({required this.label, required this.value});

  final String label;
  final String value;

  @override
  Widget build(BuildContext context) {
    return Container(
      padding: const EdgeInsets.symmetric(horizontal: 12, vertical: 10),
      decoration: BoxDecoration(
        color: const Color(0xFFF5F7FB),
        borderRadius: BorderRadius.circular(14),
        border: Border.all(color: const Color(0xFFDCE3EF)),
      ),
      child: Column(
        crossAxisAlignment: CrossAxisAlignment.start,
        children: [
          Text(
            label,
            style: const TextStyle(
              fontSize: 12,
              fontWeight: FontWeight.w500,
              color: Color(0xFF46515F),
            ),
          ),
          const SizedBox(height: 2),
          Text(
            value,
            style: const TextStyle(
              fontSize: 20,
              fontWeight: FontWeight.w700,
              color: Color(0xFF172032),
            ),
          ),
        ],
      ),
    );
  }
}
