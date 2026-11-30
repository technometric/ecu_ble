import 'dart:async';
import 'dart:convert';

import 'package:flutter/foundation.dart';
import 'package:flutter/material.dart';
import 'package:flutter_blue_plus/flutter_blue_plus.dart';

import 'ble_link.dart';

const ecuDebug = bool.fromEnvironment('ECU_DEBUG', defaultValue: kDebugMode);
const hardcodedBleId = '02:71:9A:46:83:42';
const appTitle = 'ECUPRO';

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
          bodyColor: const Color(0xFF30343B),
          displayColor: const Color(0xFF30343B),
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

  String status = 'Menunggu koneksi BLE';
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
              status = 'BLE terputus';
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
      note(ecuDebug ? 'Gagal: $e' : 'Operasi gagal. Coba lagi.');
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
    Duration timeout = const Duration(seconds: 15),
  }) async {
    final response = Completer<Map<String, dynamic>>();
    final listener = bus.stream.listen((m) {
      if (!response.isCompleted &&
          (m['type'] == type || m['type'] == 'transport_closed')) {
        response.complete(m);
      }
    });
    final timer = Timer(timeout, () {
      if (!response.isCompleted) {
        response.completeError(TimeoutException(cmd));
      }
    });
    try {
      final pair = await Future.wait<dynamic>([
        response.future,
        send(cmd, fields),
      ], eagerError: true);
      final m = pair[0] as Map<String, dynamic>;
      if (m['type'] != type || m['ok'] == false || m['success'] == false) {
        throw StateError('${m['error'] ?? m['message'] ?? m['type']}');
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
            ? 'ECU tidak merespons, tetapi BLE tetap terhubung'
            : 'BLE tidak terhubung',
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
      status: status,
      device: device,
      ecu: ecu,
      onReconnect: () => runBusy(connectDirect),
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

class HomePage extends StatelessWidget {
  const HomePage({
    super.key,
    required this.connected,
    required this.busy,
    required this.status,
    required this.device,
    required this.ecu,
    required this.onReconnect,
    required this.openDiagnostic,
    required this.openAbout,
    required this.openPinEcu,
  });

  final bool connected;
  final bool busy;
  final String status;
  final Map<String, dynamic> device;
  final Map<String, dynamic> ecu;
  final VoidCallback onReconnect;
  final VoidCallback openDiagnostic;
  final VoidCallback openAbout;
  final VoidCallback openPinEcu;

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      body: SafeArea(
        child: ListView(
          padding: const EdgeInsets.fromLTRB(24, 22, 24, 32),
          children: [
            Row(
              children: [
                RichText(
                  text: const TextSpan(
                    style: TextStyle(fontFamily: 'monospace'),
                    children: [
                      TextSpan(
                        text: 'ECU',
                        style: TextStyle(
                          color: Color(0xFFE84744),
                          fontSize: 30,
                          fontWeight: FontWeight.w900,
                          letterSpacing: 1.2,
                        ),
                      ),
                      TextSpan(
                        text: 'PRO',
                        style: TextStyle(
                          color: Color(0xFF1D2230),
                          fontSize: 30,
                          fontWeight: FontWeight.w900,
                          letterSpacing: 1.2,
                        ),
                      ),
                    ],
                  ),
                ),
                const Spacer(),
                Container(
                  width: 46,
                  height: 46,
                  decoration: BoxDecoration(
                    color: Colors.white,
                    borderRadius: BorderRadius.circular(23),
                    boxShadow: const [
                      BoxShadow(
                        color: Color(0x12000000),
                        blurRadius: 12,
                        offset: Offset(0, 4),
                      ),
                    ],
                  ),
                  child: const Icon(
                    Icons.bluetooth_audio,
                    color: Color(0xFF377DFF),
                  ),
                ),
              ],
            ),
            const SizedBox(height: 2),
            const Text(
              'SMART DIAGNOSTIC TOOL',
              style: TextStyle(
                letterSpacing: 3.2,
                fontSize: 12,
                color: Color(0xFF6C7078),
              ),
            ),
            const SizedBox(height: 22),
            _StatusBanner(
              connected: connected,
              busy: busy,
              status: status,
              version: (device['version'] ?? '0.0.5').toString(),
              onReconnect: onReconnect,
            ),
            const SizedBox(height: 28),
            const Text(
              'TOOLS',
              style: TextStyle(
                color: Color(0xFF37B9BC),
                fontWeight: FontWeight.w800,
                letterSpacing: 4,
                fontSize: 16,
              ),
            ),
            const Text(
              'Pilih fungsi yang ingin digunakan',
              style: TextStyle(
                fontFamily: 'monospace',
                color: Color(0xFF59606B),
                fontSize: 12,
              ),
            ),
            const SizedBox(height: 16),
            Row(
              children: [
                Expanded(
                  child: HomeFeatureCard(
                    title: 'DIAGNOSTIC',
                    subtitle: 'Baca DTC,\nhapus error\ndan monitor',
                    accent: const Color(0xFFF27882),
                    background: const Color(0xFFFFF1F3),
                    icon: Icons.health_and_safety_outlined,
                    enabled: true,
                    onTap: openDiagnostic,
                  ),
                ),
                const SizedBox(width: 16),
                Expanded(
                  child: HomeFeatureCard(
                    title: 'REMAP ECU',
                    subtitle: 'Edit map,\nlimiter dan\nparameter',
                    accent: const Color(0xFF8479FF),
                    background: const Color(0xFFF7F5FF),
                    icon: Icons.two_wheeler_outlined,
                    enabled: false,
                  ),
                ),
              ],
            ),
            const SizedBox(height: 16),
            Row(
              children: [
                Expanded(
                  child: HomeFeatureCard(
                    title: 'UPDATE',
                    subtitle: 'Update\nfirmware dan\npaket sistem',
                    accent: const Color(0xFF6793FF),
                    background: const Color(0xFFF1F6FF),
                    icon: Icons.system_update_alt_outlined,
                    enabled: false,
                  ),
                ),
                const SizedBox(width: 16),
                Expanded(
                  child: HomeFeatureCard(
                    title: 'ABOUT',
                    subtitle: 'Informasi\ndevice,\nfirmware',
                    accent: const Color(0xFFF0AA56),
                    background: const Color(0xFFFFF8EF),
                    icon: Icons.folder_outlined,
                    enabled: true,
                    onTap: openAbout,
                  ),
                ),
              ],
            ),
            const SizedBox(height: 16),
            Row(
              children: [
                Expanded(
                  child: HomeFeatureCard(
                    title: 'PIN ECU',
                    subtitle: 'Referensi\npinout\nkonektor ECU',
                    accent: const Color(0xFF47C47B),
                    background: const Color(0xFFF1FFF6),
                    icon: Icons.map_outlined,
                    enabled: true,
                    onTap: openPinEcu,
                  ),
                ),
                const SizedBox(width: 16),
                Expanded(
                  child: HomeFeatureCard(
                    title: 'IMMO ID',
                    subtitle: 'Akses fungsi\nimmobilizer\ndan smartkey',
                    accent: const Color(0xFF43C8CE),
                    background: const Color(0xFFF0FFFF),
                    icon: Icons.key_outlined,
                    enabled: false,
                  ),
                ),
              ],
            ),
            if (ecuDebug) ...[
              const SizedBox(height: 28),
              Text(
                'DEBUG STATUS: ${ecu['model'] ?? '—'} / ${device['id'] ?? '—'}',
                style: const TextStyle(fontSize: 12),
              ),
            ],
          ],
        ),
      ),
    );
  }
}

class _StatusBanner extends StatelessWidget {
  const _StatusBanner({
    required this.connected,
    required this.busy,
    required this.status,
    required this.version,
    required this.onReconnect,
  });

  final bool connected;
  final bool busy;
  final String status;
  final String version;
  final VoidCallback onReconnect;

  @override
  Widget build(BuildContext context) {
    final color = connected ? const Color(0xFF37C8C5) : const Color(0xFFF3A84C);
    return Container(
      padding: const EdgeInsets.all(18),
      decoration: BoxDecoration(
        color: const Color(0xFFEFFCFB),
        borderRadius: BorderRadius.circular(24),
        border: Border.all(color: const Color(0xFFC8ECEC), width: 2),
        boxShadow: const [
          BoxShadow(
            color: Color(0x10000000),
            blurRadius: 12,
            offset: Offset(0, 4),
          ),
        ],
      ),
      child: Row(
        children: [
          Container(
            width: 66,
            height: 66,
            decoration: BoxDecoration(
              color: const Color(0xFFFFF8E6),
              borderRadius: BorderRadius.circular(20),
              border: Border.all(color: const Color(0xFFECDDB0)),
            ),
            child: Center(
              child: Container(
                width: 18,
                height: 18,
                decoration: BoxDecoration(
                  color: color,
                  shape: BoxShape.circle,
                  boxShadow: [
                    BoxShadow(color: color.withOpacity(0.45), blurRadius: 10),
                  ],
                ),
              ),
            ),
          ),
          const SizedBox(width: 18),
          Expanded(
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.start,
              children: [
                Text(
                  connected ? 'BLUETOOTH SIAP' : 'BLUETOOTH STANDBY',
                  style: TextStyle(
                    color: color,
                    letterSpacing: 2,
                    fontFamily: 'monospace',
                    fontWeight: FontWeight.w800,
                    fontSize: 18,
                  ),
                ),
                const SizedBox(height: 6),
                Text(
                  status,
                  style: const TextStyle(
                    fontFamily: 'monospace',
                    color: Color(0xFF353842),
                    fontSize: 13,
                    height: 1.15,
                  ),
                ),
                if (busy)
                  const Padding(
                    padding: EdgeInsets.only(top: 10),
                    child: LinearProgressIndicator(),
                  ),
              ],
            ),
          ),
          Column(
            crossAxisAlignment: CrossAxisAlignment.end,
            children: [
              Text(
                connected ? 'BLE' : 'BT',
                style: TextStyle(color: color, fontWeight: FontWeight.w800),
              ),
              const SizedBox(height: 46),
              Text(
                version,
                style: const TextStyle(color: Color(0xFF8B8F97), fontSize: 11),
              ),
            ],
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
    required this.enabled,
    this.onTap,
  });

  final String title;
  final String subtitle;
  final Color accent;
  final Color background;
  final IconData icon;
  final bool enabled;
  final VoidCallback? onTap;

  @override
  Widget build(BuildContext context) {
    final content = Container(
      padding: const EdgeInsets.all(18),
      decoration: BoxDecoration(
        color: background,
        borderRadius: BorderRadius.circular(24),
        border: Border.all(color: accent.withOpacity(0.35), width: 2),
        boxShadow: const [
          BoxShadow(
            color: Color(0x10000000),
            blurRadius: 10,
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
              fontFamily: 'monospace',
              fontWeight: FontWeight.w800,
              letterSpacing: 1.2,
              fontSize: 16,
            ),
          ),
          const SizedBox(height: 14),
          Row(
            children: [
              Container(
                width: 92,
                height: 92,
                decoration: BoxDecoration(
                  color: Colors.white.withOpacity(enabled ? 0.65 : 0.5),
                  borderRadius: BorderRadius.circular(22),
                  border: Border.all(color: accent.withOpacity(0.5), width: 2),
                ),
                child: Icon(icon, size: 40, color: accent),
              ),
              const SizedBox(width: 14),
              Expanded(
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.start,
                  children: [
                    Text(
                      subtitle,
                      style: TextStyle(
                        fontFamily: 'monospace',
                        height: 1.18,
                        color: enabled
                            ? const Color(0xFF434954)
                            : const Color(0xFF9DA1A9),
                      ),
                    ),
                    const SizedBox(height: 16),
                    Row(
                      children: [
                        Container(
                          width: 56,
                          height: 6,
                          decoration: BoxDecoration(
                            color: accent,
                            borderRadius: BorderRadius.circular(99),
                          ),
                        ),
                        const Spacer(),
                        Icon(
                          Icons.arrow_forward_ios_rounded,
                          color: accent.withOpacity(enabled ? 1 : 0.4),
                          size: 18,
                        ),
                      ],
                    ),
                  ],
                ),
              ),
            ],
          ),
          if (!enabled) ...[
            const SizedBox(height: 10),
            const Text(
              'Segera hadir',
              style: TextStyle(fontSize: 11, color: Color(0xFF9AA0A8)),
            ),
          ],
        ],
      ),
    );
    return InkWell(
      borderRadius: BorderRadius.circular(24),
      onTap: enabled ? onTap : null,
      child: content,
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
            letterSpacing: 5,
            fontFamily: 'monospace',
            fontWeight: FontWeight.w800,
          ),
        ),
      ),
      body: ListView(
        padding: const EdgeInsets.all(24),
        children: [
          const Divider(),
          BrandCard(
            title: 'HONDA',
            subtitle: 'Diagnostic ECU Honda',
            accent: const Color(0xFFF27882),
            background: const Color(0xFFFFF0F2),
            logoText: 'HONDA',
            onTap: onOpenHonda,
          ),
          const SizedBox(height: 22),
          const BrandCard(
            title: 'YAMAHA',
            subtitle: 'Diagnostic ECU Yamaha',
            accent: Color(0xFF6FA3F7),
            background: Color(0xFFF1F6FF),
            logoText: 'YAMAHA',
            enabled: false,
          ),
          const SizedBox(height: 28),
          Text(
            connected ? 'BLE siap • $status' : 'BLE belum siap',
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
              width: 88,
              height: 88,
              decoration: BoxDecoration(
                color: Colors.white.withOpacity(0.65),
                borderRadius: BorderRadius.circular(18),
                border: Border.all(color: accent.withOpacity(0.4)),
              ),
              child: Center(
                child: Text(
                  logoText,
                  textAlign: TextAlign.center,
                  style: TextStyle(
                    color: accent,
                    fontWeight: FontWeight.w900,
                    fontSize: 18,
                  ),
                ),
              ),
            ),
            const SizedBox(width: 18),
            Expanded(
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Text(
                    title,
                    style: TextStyle(
                      color: accent,
                      fontFamily: 'monospace',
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
                          : const Color(0xFF9BA0A8),
                      fontFamily: 'monospace',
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
                          color: Color(0xFF9AA0A8),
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
            title: connected ? 'BLE CONNECTED' : 'BLE OFFLINE',
            subtitle: status,
            accent: connected
                ? const Color(0xFF37C8C5)
                : const Color(0xFFF3A84C),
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
              style: const TextStyle(fontFamily: 'monospace', height: 1.45),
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
                    style: TextStyle(fontFamily: 'monospace'),
                  )
                : Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    children: [
                      for (final d in dtcs)
                        Padding(
                          padding: const EdgeInsets.only(bottom: 6),
                          child: Text(
                            '${d['code'] ?? 'DTC'} - ${d['desc'] ?? d['description'] ?? ''}',
                            style: const TextStyle(fontFamily: 'monospace'),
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
                ? const Color(0xFF37C8C5)
                : const Color(0xFFF3A84C),
          ),
          const SizedBox(height: 16),
          _CardPanel(
            title: 'APP INFO',
            child: const Text(
              'Nama aplikasi: ECUPRO\n'
              'Mode komunikasi: BLE direct connect\n'
              'Fitur aktif: Diagnostic, About, PIN ECU',
              style: TextStyle(fontFamily: 'monospace', height: 1.45),
            ),
          ),
          const SizedBox(height: 16),
          _CardPanel(
            title: 'FIRMWARE INFO',
            child: Text(
              'Protocol: ${device['protocol'] ?? '—'}\n'
              'Firmware: ${device['version'] ?? '—'}\n'
              'Device ID: ${device['id'] ?? '—'}\n'
              'Connected: ${connected ? 'YES' : 'NO'}',
              style: const TextStyle(fontFamily: 'monospace', height: 1.45),
            ),
          ),
          const SizedBox(height: 16),
          _CardPanel(
            title: 'ECU LAST INFO',
            child: Text(
              'Model: ${ecu['model'] ?? '—'}\n'
              'Part: ${ecu['part'] ?? '—'}\n'
              'ECM ID: ${ecu['rawId'] ?? '—'}',
              style: const TextStyle(fontFamily: 'monospace', height: 1.45),
            ),
          ),
        ],
      ),
    );
  }
}

class PinEcuPage extends StatelessWidget {
  const PinEcuPage({super.key});

  @override
  Widget build(BuildContext context) {
    return Scaffold(
      appBar: AppBar(title: const Text('PIN ECU'), centerTitle: true),
      body: ListView(
        padding: const EdgeInsets.all(20),
        children: const [
          _CardPanel(
            title: 'HONDA 4P / DLC',
            child: Text(
              'Referensi pinout belum diverifikasi. Gunakan diagram servis sesuai model ECU.',
              style: TextStyle(fontFamily: 'monospace', height: 1.45),
            ),
          ),
          SizedBox(height: 16),
          _CardPanel(
            title: 'CATATAN',
            child: Text(
              'Halaman ini sementara berisi referensi dasar pinout.\n'
              'Gambar konektor dan database model ECU bisa ditambah di update berikutnya.',
              style: TextStyle(fontFamily: 'monospace', height: 1.45),
            ),
          ),
        ],
      ),
    );
  }
}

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
              fontFamily: 'monospace',
              fontSize: 18,
              letterSpacing: 2,
              fontWeight: FontWeight.w800,
            ),
          ),
          const SizedBox(height: 8),
          Text(
            subtitle,
            style: const TextStyle(fontFamily: 'monospace', fontSize: 13),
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
              fontFamily: 'monospace',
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
            style: const TextStyle(fontSize: 10, color: Color(0xFF70757E)),
          ),
          const SizedBox(height: 2),
          Text(value, style: const TextStyle(fontWeight: FontWeight.w700)),
        ],
      ),
    );
  }
}
