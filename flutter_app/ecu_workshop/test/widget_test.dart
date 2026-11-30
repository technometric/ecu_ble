import 'package:flutter_test/flutter_test.dart';
import 'package:ecu_workshop/main.dart';

import 'dart:typed_data';

void main() {
  test('CRC32 canonical vector', () {
    expect(crc32(Uint8List.fromList('123456789'.codeUnits)), 0xcbf43926);
  });
}
