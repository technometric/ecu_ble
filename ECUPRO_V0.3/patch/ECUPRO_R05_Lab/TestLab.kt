import com.ecupro.diag.*
import java.io.File
fun main(args:Array<String>){
 var primary=0;var dtc=0;var ids=0;var aux=0
 for(line in File(args[0]).readLines()){
 val b=line.chunked(2).map{it.toInt(16).toByte()}.toByteArray();val s=b[2].toInt() and 255;val t=b[3].toInt() and 255
 if(s==0x71 && t==0){check(b.size==15);check(HondaDiag.ecuId(byteArrayOf(0xab.toByte())+b.copyOfRange(4,9))=="0101AE0F01");ids++}
 else if(s==0x71){val d=HondaDiag.decode(b)!!;if(t in listOf(16,17,19,22,23)){check(d.values["rpm"]==1500.0);check(d.values["ect_c"]==50.0);check(d.values["ect_v"]==1.71875);primary++}else aux++}
 else {val d=DtcDiag.decode(b)!!;check(d.codes==if(s==0x74&&t==1)listOf("7-1","8-2")else emptyList());val bad=b.clone();bad[11]=(bad[11]+1).toByte();check(DtcDiag.decode(bad)==null);dtc++}
 }
 println("PASS primary=$primary aux=$aux dtc=$dtc ids=$ids")
}
