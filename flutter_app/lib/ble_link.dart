import 'dart:async';
import 'dart:convert';

import 'package:flutter_blue_plus/flutter_blue_plus.dart';
import 'package:permission_handler/permission_handler.dart';
import 'package:device_info_plus/device_info_plus.dart';

class BleLink {
  static final service = Guid('6e400001-b5a3-f393-e0a9-e50e24dcca9e');
  static final rx = Guid('6e400002-b5a3-f393-e0a9-e50e24dcca9e');
  static final tx = Guid('6e400003-b5a3-f393-e0a9-e50e24dcca9e');
  final lines = StreamController<String>.broadcast();
  BluetoothDevice? device;
  BluetoothCharacteristic? writer;
  StreamSubscription? notification, connection;
  final buffer = <int>[];
  bool dropping = false;
  Future<void> prepare() async {
    final sdk = (await DeviceInfoPlugin().androidInfo).version.sdkInt;
    final permissions = sdk >= 31
        ? [Permission.bluetoothConnect]
        : <Permission>[];
    final granted = await permissions.request();
    if (granted.values.any((p) => !p.isGranted))
      throw StateError('Izinkan akses Perangkat di Sekitar');
    if (await FlutterBluePlus.adapterState.first != BluetoothAdapterState.on)
      throw StateError('Aktifkan koneksi nirkabel di HP');
  }

  Future<void> connect(
    BluetoothDevice d, {
    Duration timeout = const Duration(seconds: 15),
  }) async {
    await close();
    device = d;
    try {
      await d.connect(timeout: timeout, mtu: null);
      try {
        await d.requestMtu(247);
      } catch (_) {} // 23-byte MTU fallback
      final services = await d.discoverServices();
      final s = services.singleWhere((s) => s.uuid == service);
      writer = s.characteristics.singleWhere((c) => c.uuid == rx);
      final reader = s.characteristics.singleWhere((c) => c.uuid == tx);
      notification = reader.onValueReceived.listen(
        (data) {
          for (final b in data) {
            if (dropping) {
              if (b == 10) dropping = false;
              continue;
            }
            if (b == 10) {
              final frame = List<int>.of(buffer);
              buffer.clear();
              try {
                final line = utf8.decode(frame, allowMalformed: false).trim();
                if (line.isNotEmpty) lines.add(line);
              } catch (e) {
                lines.addError(e);
              }
            } else {
              buffer.add(b);
              if (buffer.length > 32768) {
                buffer.clear();
                dropping = true;
                lines.addError(StateError("RX frame too large"));
              }
            }
          }
        },
        onError: (Object e) {
          lines.addError(e);
        },
      );
      await reader.setNotifyValue(true);
      connection = d.connectionState.listen((state) {
        if (state == BluetoothConnectionState.disconnected) {
          writer = null;
          buffer.clear();
          lines.add('{"type":"transport_closed"}');
        }
      });
    } catch (_) {
      await close();
      rethrow;
    }
  }

  Future<void> setTransferPriority(bool high) async {
    try {
      await device?.requestConnectionPriority(
        connectionPriorityRequest: high
            ? ConnectionPriority.high
            : ConnectionPriority.balanced,
      );
    } catch (_) {
      // Continue at the negotiated link speed if Android rejects the request.
    }
  }

  Future<void> send(String line) async {
    final c = writer;
    final d = device;
    if (c == null || d == null) throw StateError('Antarmuka belum terhubung');
    final bytes = utf8.encode(line);
    final max = d.mtuNow - 3;
    if (max < 1) throw StateError('Koneksi antarmuka belum siap');
    for (var i = 0; i < bytes.length; i += max) {
      if (writer != c) throw StateError('Koneksi antarmuka terputus');
      await c.write(
        bytes.sublist(i, (i + max < bytes.length) ? i + max : bytes.length),
        withoutResponse: false,
      );
    }
  }

  Future<void> close() async {
    final d = device;
    device = null;
    writer = null;
    await notification?.cancel();
    notification = null;
    await connection?.cancel();
    connection = null;
    buffer.clear();
    dropping = false;
    if (d != null) {
      await d.disconnect();
      lines.add('{"type":"transport_closed"}');
    }
  }

  Future<void> dispose() async {
    await close();
    await lines.close();
  }
}
