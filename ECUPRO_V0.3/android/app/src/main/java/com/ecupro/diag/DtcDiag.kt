package com.ecupro.diag
object DtcDiag {
    data class Page(val service:Int,val page:Int,val codes:List<String>)
    fun decode(b:ByteArray):Page? {
        if(b.size!=12)return null
        fun u(i:Int)=b[i].toInt() and 255
        if(u(0)!=2 || u(1)!=12 || u(2) !in listOf(0x73,0x74) || u(3)==0 || u(4)!=0 || (b.sumOf{it.toInt() and 255} and 255)!=0)return null
        return Page(u(2),u(3),listOf(5,7,9).mapNotNull{i->if(u(i)==0 && u(i+1)==0)null else "${u(i)}-${u(i+1)}"})
    }
}
