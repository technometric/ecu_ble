package com.ecupro.diag

/** Raw K-line response decoder. No Android dependencies. Offsets include header. */
object HondaDiag {
    const val SERVICE = "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
    const val WRITE = "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"
    const val NOTIFY = "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"
    data class Sample(val table: Int, val values: Map<String, Double>, val flags: Map<String, String> = emptyMap())
    fun decode(frame: ByteArray): Sample? {
        fun u(i: Int) = frame[i].toInt() and 255
        fun u16(i: Int) = (u(i) shl 8) or u(i+1)
        fun volt(i: Int) = u(i)*5.0/256.0
        // Strict raw K-line frame validation (not necessarily identical to original BLE framing).
        if(frame.size<5 || u(0)!=2 || u(1)!=frame.size || u(2)!=0x71 || (frame.sumOf{it.toInt() and 255} and 255)!=0) return null
        val t=u(3)
        val data=linkedMapOf<String,Double>()
        val flags=linkedMapOf<String,String>()
        fun put(key: String, value: Number) { data[key]=value.toDouble() }
        when(t) {
            0x10,0x11,0x13 -> {
                if(frame.size < if(t==0x13) 19 else 22) return null
                put("rpm",u16(4)); put("tps_v",volt(6)); put("tps_deg",u(7)/2.0)
                put("ect_v",volt(8)); put("ect_c",u(9)-40)
                put("iat_v",volt(10)); put("iat_c",u(11)-40)
                put("map_v",volt(12)); put("map_raw",u(13))
                if(t==0x13) { put("battery_v",u(14)/10.0); put("injection_ms",u(15)/400.0); put("ignition_deg",u(17)/2.0-64) }
                else { put("battery_v",u(16)/10.0); put("speed_raw",u(17)); put("injection_ms",u(18)/200.0); put("ignition_deg",u(20)/2.0-64) }
            }
            0x17 -> {
                if(frame.size<21) return null
                put("rpm",u16(4)); put("tps_v",volt(6)); put("tps_deg",u(7)/2.0)
                // V0.4.2: original processtabel17 uses 0xFF as the fallback marker,
                // not equality between the two ECT fields. Select each field independently.
                val ectVoltIndex = if (u(12) == 0xFF) 8 else 12
                val ectTempIndex = if (u(13) == 0xFF) 9 else 13
                put("ect_v", volt(ectVoltIndex))
                put("ect_c", u(ectTempIndex) - 40)
                put("battery_v",u(14)/10.0); put("injection_ms",u(15)/200.0); put("ignition_deg",u(17)/2.0-64)
                put("mode",when(u(18)){60->3;89->4;128->1;102,103->2;else->0}); put("speed_raw",u(19))
            }
            0x16 -> {
                if(frame.size<28) return null
                put("rpm",u16(4)); put("ap1_v",volt(6)); put("ap2_v",volt(7)); put("ap1_deg",u(8)/2.0); put("ap2_deg",u(9)/2.0)
                put("tp1_v",volt(10)); put("tp2_v",volt(11)); put("tp1_deg",u(12)/2.0); put("tp2_deg",u(13)/2.0)
                put("ect_v",volt(15)); put("ect_c",u(16)-40); put("iat_v",volt(17)); put("iat_c",u(18)-40)
                put("map_v",volt(19)); put("map_raw",u(20)); put("battery_v",u(23)/10.0); put("speed_raw",u(24)); put("injection_ms",u(25)/200.0); put("ignition_deg",u(26)/2.0-64)
            }
            0x20 -> {
                if(frame.size!=8) return null
                put("o2",u16(4)/13.1427/1000.0); put("o2_v",u(4)/195.195); put("fuel_trim_ratio",u(5)/128.257); put("afr_est",data.getValue("fuel_trim_ratio")*14.76)
            }
            0xd1 -> {
                if(frame.size!=11) return null
                // Preserve raw values rather than guessing switch polarity/meaning.
                // Mirrors original APK nibble comparisons; verify polarity on physical ECU.
                flags["bas"]=if((u(4) shr 4)==1) "ON" else "OFF"
                flags["ssw"]=if((u(4) shr 4)==2) "ON" else "OFF"
                flags["starter"]=if((u(4) and 15)==2) "ON" else "OFF"
                when(u(4) and 15) { 1 -> flags["gear"]="Netral"; 0 -> flags["gear"]="OnGear" }
                flags["pump"]=if((u(8) and 15) in listOf(1,5)) "ON" else "OFF"
                flags["fan"]=if((u(9) and 15)==1) "ON" else "OFF"
            }
            else -> return null
        }
        return Sample(t,data,flags)
    }
    fun ecuId(notification: ByteArray): String? = if(notification.size>=6 && (notification[0].toInt() and 255)==0xab)
        notification.copyOfRange(1,6).joinToString(""){ "%02X".format(it.toInt() and 255) } else null
}
