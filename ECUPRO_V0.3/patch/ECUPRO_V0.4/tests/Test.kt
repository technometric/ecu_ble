import com.ecupro.diag.HondaDiag
import kotlin.math.abs
fun packet(t:Int, size:Int, fill: (ByteArray)->Unit):ByteArray {
    val b=ByteArray(size); b[0]=2;b[1]=size.toByte();b[2]=0x71;b[3]=t.toByte();fill(b)
    b[b.lastIndex]=(-b.dropLast(1).sumOf{it.toInt() and 255}).toByte(); return b
}
fun close(a:Double,b:Double,t:Double=0.0001) { check(abs(a-b)<t) { "$a != $b" } }
fun main() {
    val o=packet(0x20,8){it[4]=197.toByte();it[5]=128.toByte()}
    val s=HondaDiag.decode(o)!!.values
    close(s.getValue("o2"),3.8470); close(s.getValue("o2_v"),1.0092); close(s.getValue("fuel_trim_ratio"),0.9980); close(s.getValue("afr_est"),14.7305)
    val t=packet(0x17,24){it[8]=255.toByte();it[12]=255.toByte();it[9]=10;it[13]=10;it[14]=121;it[17]=128.toByte();it[18]=128.toByte()}
    val v=HondaDiag.decode(t)!!.values
    close(v.getValue("ect_v"),4.98047);close(v.getValue("ect_c"),-30.0);close(v.getValue("battery_v"),12.1);close(v.getValue("mode"),1.0)
    val mismatch=packet(0x17,24){it[8]=255.toByte();it[12]=255.toByte();it[9]=10;it[13]=0;it[14]=121}
    val m=HondaDiag.decode(mismatch)!!
    close(m.values.getValue("ect_c"),-30.0);check("ect_c" !in m.flags)
    val fallback=HondaDiag.decode(packet(0xd1,11){it[4]=0x32})!!.flags
    check(fallback["bas"]=="OFF" && fallback["ssw"]=="OFF" && fallback["starter"]=="ON")
    o[7]=0; check(HondaDiag.decode(o)==null)
    check(HondaDiag.decode(byteArrayOf(2,8,0x71,0x20))==null)
    check(HondaDiag.ecuId(byteArrayOf(0xab.toByte(),1,1,0xa1.toByte(),0x0f,1))=="0101A10F01")
    val d=packet(0xd1,11){it[4]=0x20;it[8]=0x01;it[9]=0x01}
    val flags=HondaDiag.decode(d)!!.flags
    check(flags["bas"]=="OFF" && flags["ssw"]=="ON" && flags["starter"]=="OFF")
    check(flags["pump"]=="ON" && flags["fan"]=="ON")
    val report=com.ecupro.diag.ReceiptFormat.render("VARIO||BEAT 110 K46-N01\nECM ID: 0101A10F01","HOLD / nilai terakhir", listOf("Engine Coolant Temp" to "-30.0 °C", "Oxygen Sensor O2 Volt" to "1.0092 V", "Missing" to "—"),java.util.Date(0))
    check(report.lines().all{it.length<=32});check("-30.0 C" in report);check("0101A10F01" in report);check("Belum dibaca" in report);check("--" in report)
    val bytes=com.ecupro.diag.ReceiptFormat.escPos(report);check(bytes.take(2)==listOf<Byte>(0x1b,0x40));check(bytes.takeLast(3)==listOf<Byte>(10,10,10))
    println(report)
    println("PASS: synthetic T20, T17, D1, invalid frame and ECM ID tests")
}
