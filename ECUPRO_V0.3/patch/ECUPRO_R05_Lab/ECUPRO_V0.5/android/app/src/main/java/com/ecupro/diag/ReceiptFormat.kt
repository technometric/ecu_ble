package com.ecupro.diag

import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/** 58-mm receipt, 32 ASCII columns, explicit missing values. No network or Android dependency. */
object ReceiptFormat {
    private fun ascii(s:String)=s.replace("°C","C").replace("°","deg").replace("—","--").replace("•","-")
        .replace(Regex("[^\\x20-\\x7E\\n]"),"?")
    fun render(profile:String, mode:String, rows:List<Pair<String,String>>, date:Date, dtc:List<String> = emptyList(), dtcRead:Boolean=false):String {
        val width=32
        val line="-".repeat(width)
        return buildString {
            fun wrap(s:String){ascii(s).split('\n').forEach{ part -> if(part.isEmpty())appendLine() else part.chunked(width).forEach{appendLine(it)} }}
            appendLine("       ECUPRO DIAGNOSTIC")
            appendLine(line)
            appendLine(SimpleDateFormat("dd/MM/yyyy HH:mm:ss",Locale.US).format(date))
            wrap(profile);wrap(mode);appendLine(line)
            rows.forEach{(name,value)->
                val a=ascii(name);val b=ascii(value).replace(" degC"," C")
                if(a.length+b.length+1<=width)appendLine(a.padEnd(width-b.length)+b)
                else {wrap(a); if(b.length<=width)appendLine(b.padStart(width))else wrap(b)}
            }
            appendLine(line);appendLine("DTC:")
            if(!dtcRead){appendLine("Belum lengkap / diverifikasi");dtc.forEach{wrap(it)}}
            else if(dtc.isEmpty())appendLine("5 halaman kosong (terbatas)") else {appendLine("Cakupan 5 halaman");dtc.forEach{wrap(it)}}
            appendLine(line);appendLine("Hasil pembacaan, bukan vonis.")
        }
    }
    fun escPos(report:String):ByteArray=byteArrayOf(0x1b,0x40,0x1b,0x61,0)+ascii(report).toByteArray(Charsets.US_ASCII)+byteArrayOf(10,10,10)
}
