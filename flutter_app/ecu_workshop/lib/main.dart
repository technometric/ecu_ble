import 'dart:async';
import 'dart:convert';
import 'dart:typed_data';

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
  final updates = ChangeNotifier();
  @override
  void setState(VoidCallback fn) { super.setState(fn); updates.notifyListeners(); }
  final bus = StreamController<Map<String, dynamic>>.broadcast(sync: true);
  final logs = <String>[];
  final dtcs = <Map<String, dynamic>>[];

  StreamSubscription? sub;
  Timer? reconnectTimer;

  bool autoConnect = true;
  bool connected = false;
  bool busy = false;
  bool streaming = false;

  String status = 'Menunggu interface';
  Map<String, dynamic> device = {};
  Map<String, dynamic> ecu = {};
  Map<String, dynamic> live = {};

  @override
  void initState() {
    super.initState();
    sub = link.lines.stream.listen(
      (raw) {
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
      },
      onError: (Object e) => debugNote('BLE stream: $e'),
    );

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

  Future<void> send(String name, [Map<String, dynamic> fields = const {}]) async {
    await link.send(jsonEncode({'type': 'cmd', 'name': name, ...fields}) + '\n');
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
      final pair = await Future.wait<dynamic>([response.future, send(cmd, fields)], eagerError: true);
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
      if (busy) { scheduleReconnect(); return; }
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
      if (!mounted || link.writer == null) throw StateError('Interface offline');
      reconnectTimer?.cancel();
      setState(() { connected = true; device = id; ecu = {}; live = {}; });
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
      note(connected
          ? 'ECU tidak merespons. Interface tetap terhubung.'
          : 'Interface tidak terhubung');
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
      device: device,
      ecu: ecu,
      openDiagnostic: () {
        Navigator.push(
          context,
          MaterialPageRoute(
            builder: (_) => AnimatedBuilder(animation: updates, builder: (_, __) => DiagnosticMenuPage(
              connected: connected,
              status: status,
              onOpenHonda: () {
                Navigator.push(
                  context,
                  MaterialPageRoute(
                    builder: (_) => AnimatedBuilder(animation: updates, builder: (_, __) => HondaDiagnosticPage(
                      connected: connected,
                      status: status,
                      ecu: ecu,
                      live: live,
                      dtcs: dtcs,
                      streaming: streaming,
                      onInfo: connected && !busy ? () => runBusy(info) : null,
                      onStartLive: connected && !busy && ecu['success']==true && !streaming ? () => runBusy(startLive) : null,
                      onStopLive: connected && !busy && streaming ? () => runBusy(stopLive) : null,
                      onReadDtc: connected && !busy && ecu['success']==true ? () => runBusy(readDtc) : null,
                    )),
                  ),
                );
              },
            )),
          ),
        );
      },
      openAbout: () {
        Navigator.push(
          context,
          MaterialPageRoute(
            builder: (_) => AnimatedBuilder(animation: updates, builder: (_, __) => AboutPage(
              connected: connected,
              status: status,
              device: device,
              ecu: ecu,
            )),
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
    required this.device,
    required this.ecu,
    required this.openDiagnostic,
    required this.openAbout,
    required this.openPinEcu,
  });

  final bool connected, busy;
  final Map<String, dynamic> device, ecu;
  final VoidCallback openDiagnostic, openAbout, openPinEcu;

  @override
  Widget build(BuildContext context) {
    final cards = <Widget>[
      HomeFeatureCard(title: 'DIAGNOSTIC', subtitle: 'Baca DTC dan monitor sensor', accent: const Color(0xFFCF505F), background: const Color(0xFFFFF1F3), icon: Icons.health_and_safety_outlined, onTap: openDiagnostic),
      const HomeFeatureCard(title: 'REMAP ECU', subtitle: 'Edit map dan limiter', accent: Color(0xFF7865DA), background: Color(0xFFF4F0FF), icon: Icons.two_wheeler_outlined),
      const HomeFeatureCard(title: 'UPDATE', subtitle: 'Pembaruan firmware', accent: Color(0xFF4F80D5), background: Color(0xFFF0F5FF), icon: Icons.system_update_alt_outlined),
      HomeFeatureCard(title: 'ABOUT', subtitle: 'Informasi perangkat', accent: const Color(0xFFBD802C), background: const Color(0xFFFFF7EB), icon: Icons.info_outline, onTap: openAbout),
      HomeFeatureCard(title: 'PIN ECU', subtitle: 'Referensi pin konektor', accent: const Color(0xFF31975D), background: const Color(0xFFEDFBF2), icon: Icons.electrical_services_outlined, onTap: openPinEcu),
      const HomeFeatureCard(title: 'IMMO ID', subtitle: 'Immobilizer dan smartkey', accent: Color(0xFF239C9D), background: Color(0xFFECFBFA), icon: Icons.key_outlined),
    ];
    return Scaffold(
      body: SafeArea(
        child: LayoutBuilder(builder: (context, constraints) {
          final width = constraints.maxWidth;
          final inset = width < 360 ? 12.0 : 16.0;
          final contentWidth = (width - inset * 2).clamp(0.0, 620.0).toDouble();
          final textScale = MediaQuery.textScalerOf(context).scale(14) / 14;
          // Two columns on normal phones. Large accessibility text or very
          // narrow windows get one column rather than crushed descriptions.
          final columns = contentWidth >= 280 && textScale <= 1.3 ? 2 : 1;
          return SingleChildScrollView(
            padding: EdgeInsets.fromLTRB(inset, 16, inset, 24),
            child: Center(
              child: SizedBox(
                width: contentWidth,
                child: Column(
                  crossAxisAlignment: CrossAxisAlignment.stretch,
                  children: [
                    const Text.rich(TextSpan(
                      style: TextStyle(fontSize: 28, fontWeight: FontWeight.w900, letterSpacing: .4),
                      children: [
                        TextSpan(text: 'ECU', style: TextStyle(color: Color(0xFFE84744))),
                        TextSpan(text: 'PRO', style: TextStyle(color: Color(0xFF1D2230))),
                      ],
                    )),
                    const SizedBox(height: 3),
                    const Text('SMART DIAGNOSTIC TOOL', style: TextStyle(fontSize: 10, letterSpacing: 2.1, color: Color(0xFF6C7078))),
                    const SizedBox(height: 18),
                    _StatusBanner(connected: connected, busy: busy, version: (device['version'] ?? '').toString()),
                    const SizedBox(height: 20),
                    const Text('TOOLS', style: TextStyle(color: Color(0xFF208F91), fontWeight: FontWeight.w800, letterSpacing: 2.5, fontSize: 14)),
                    const SizedBox(height: 2),
                    const Text('Pilih fungsi yang ingin digunakan', style: TextStyle(color: Color(0xFF59606B), fontSize: 12)),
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
                      if (i + columns < cards.length) const SizedBox(height: 10),
                    ],
                    if (ecuDebug) ...[
                      const SizedBox(height: 16),
                      Text('DEBUG: ${ecu['model'] ?? '—'}', style: const TextStyle(fontSize: 11, color: Color(0xFF70757E))),
                    ],
                  ],
                ),
              ),
            ),
          );
        }),
      ),
    );
  }
}

class _StatusBanner extends StatelessWidget {
  const _StatusBanner({required this.connected, required this.busy, required this.version});
  final bool connected, busy;
  final String version;

  @override
  Widget build(BuildContext context) {
    final color = connected ? const Color(0xFF208F76) : const Color(0xFFAD741E);
    return Container(
      padding: const EdgeInsets.all(12),
      decoration: BoxDecoration(
        gradient: LinearGradient(colors: connected ? const [Color(0xFFE2F5EF), Color(0xFFF4FAF9)] : const [Color(0xFFFFF4E2), Color(0xFFF8F7F4)]),
        borderRadius: BorderRadius.circular(20),
        border: Border.all(color: color.withOpacity(.23)),
      ),
      child: Row(
        children: [
          Container(
            width: 42, height: 42,
            decoration: BoxDecoration(color: color.withOpacity(.10), borderRadius: BorderRadius.circular(13)),
            child: Center(child: Container(width: 12, height: 12, decoration: BoxDecoration(color: color, shape: BoxShape.circle))),
          ),
          const SizedBox(width: 10),
          Expanded(child: Column(
            crossAxisAlignment: CrossAxisAlignment.start,
            children: [
              Text(connected ? 'INTERFACE SIAP' : 'INTERFACE STANDBY', style: TextStyle(color: color, fontSize: 14, fontWeight: FontWeight.w800, letterSpacing: .5)),
              const SizedBox(height: 4),
              Text(connected ? 'Perangkat terhubung otomatis' : busy ? 'Menghubungkan perangkat...' : 'Menunggu perangkat menyala', style: const TextStyle(fontSize: 12, height: 1.3, color: Color(0xFF434954))),
              if (connected && version.isNotEmpty) ...[
                const SizedBox(height: 4),
                Text('Firmware $version', style: const TextStyle(fontSize: 10, color: Color(0xFF626A72))),
              ],
              if (!connected && busy) ...[
                const SizedBox(height: 7),
                LinearProgressIndicator(minHeight: 2, color: color),
              ],
            ],
          )),
        ],
      ),
    );
  }
}

class HomeFeatureCard extends StatelessWidget {
  const HomeFeatureCard({super.key, required this.title, required this.subtitle, required this.accent, required this.background, required this.icon, this.onTap});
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
        shape: RoundedRectangleBorder(borderRadius: BorderRadius.circular(18), side: BorderSide(color: accent.withOpacity(.28))),
        clipBehavior: Clip.antiAlias,
        child: InkWell(
          onTap: onTap,
          child: Padding(
            padding: const EdgeInsets.all(11),
            child: Column(
              crossAxisAlignment: CrossAxisAlignment.stretch,
              mainAxisAlignment: MainAxisAlignment.spaceBetween,
              children: [
                Text(title, textAlign: TextAlign.center, style: const TextStyle(fontSize: 13, letterSpacing: .15, fontWeight: FontWeight.w800, color: Color(0xFF262B34))),
                const SizedBox(height: 10),
                Row(
                  crossAxisAlignment: CrossAxisAlignment.center,
                  children: [
                    // Flex sizing reserves at least twice as much width for
                    // description as for the icon, even on a narrow phone.
                    Flexible(
                      flex: 1,
                      child: Container(
                        constraints: const BoxConstraints(maxWidth: 58),
                        width: double.infinity,
                        child: AspectRatio(
                          aspectRatio: 1,
                          child: DecoratedBox(
                            decoration: BoxDecoration(color: accent.withOpacity(.09), borderRadius: BorderRadius.circular(13), border: Border.all(color: accent.withOpacity(.24))),
                            child: Center(child: FittedBox(fit: BoxFit.scaleDown, child: Padding(padding: const EdgeInsets.all(6), child: Icon(icon, size: 28, color: accent.withOpacity(enabled ? 1 : .6))))),
                          ),
                        ),
                      ),
                    ),
                    const SizedBox(width: 8),
                    Expanded(flex: 2, child: Text(subtitle, style: TextStyle(fontSize: 11.5, height: 1.25, color: enabled ? const Color(0xFF434954) : const Color(0xFF747982)))),
                  ],
                ),
                const SizedBox(height: 9),
                Row(children: [
                  Container(width: 20, height: 3, decoration: BoxDecoration(color: accent.withOpacity(enabled ? 1 : .45), borderRadius: BorderRadius.circular(8))),
                  const SizedBox(width: 5),
                  Expanded(child: enabled ? const SizedBox.shrink() : const Text('Segera hadir', textAlign: TextAlign.end, style: TextStyle(fontSize: 9, color: Color(0xFF747982)))),
                  if (enabled) Icon(Icons.chevron_right_rounded, color: accent, size: 18),
                ]),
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
            fontFamily: 'monospace',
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
            connected ? 'Interface siap • $status' : 'Interface belum siap',
            style: const TextStyle(fontSize: 12, color: Color(0xFF68707B)),
          )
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
                child: FittedBox(fit: BoxFit.scaleDown, child: Text(
                  logoText,
                  textAlign: TextAlign.center,
                  style: TextStyle(
                    color: accent,
                    fontWeight: FontWeight.w900,
                    fontSize: 10,
                  ),
                )),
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
                        style:
                            TextStyle(fontSize: 11, color: Color(0xFF9AA0A8)),
                      ),
                    ),
                ],
              ),
            ),
            Icon(
              Icons.arrow_forward_ios_rounded,
              color: accent.withOpacity(enabled ? 1 : 0.4),
            )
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
      appBar: AppBar(
        title: const Text('Honda Diagnostic'),
        centerTitle: true,
      ),
      body: ListView(
        padding: const EdgeInsets.all(20),
        children: [
          _InfoPanel(
            title: connected ? 'INTERFACE TERHUBUNG' : 'INTERFACE OFFLINE',
            subtitle: status,
            accent: connected ? const Color(0xFF37C8C5) : const Color(0xFFF3A84C),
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
              OutlinedButton(onPressed: onReadDtc, child: const Text('READ DTC')),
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
                  _ValueChip(label: key.toUpperCase(), value: '${live[key] ?? '—'}'),
                _ValueChip(label: 'STATUS', value: streaming ? 'LIVE' : 'STOP'),
              ],
            ),
          ),
          const SizedBox(height: 16),
          _CardPanel(
            title: 'DTC',
            child: dtcs.isEmpty
                ? const Text('Belum ada data DTC', style: TextStyle(fontFamily: 'monospace'))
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
                        )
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
            accent: connected ? const Color(0xFF37C8C5) : const Color(0xFFF3A84C),
          ),
          const SizedBox(height: 16),
          _CardPanel(
            title: 'APP INFO',
            child: const Text(
              'Nama aplikasi: ECUPRO\n'
              'Koneksi: Otomatis\n'
              'Fitur aktif: Diagnostic, About, PIN ECU',
              style: TextStyle(fontFamily: 'monospace', height: 1.45),
            ),
          ),
          const SizedBox(height: 16),
          _CardPanel(
            title: 'FIRMWARE INFO',
            child: Text(
              'Firmware: ${device['version'] ?? '—'}\n'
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
          )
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
          )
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
          Text(label, style: const TextStyle(fontSize: 10, color: Color(0xFF70757E))),
          const SizedBox(height: 2),
          Text(value, style: const TextStyle(fontWeight: FontWeight.w700)),
        ],
      ),
    );
  }
}
