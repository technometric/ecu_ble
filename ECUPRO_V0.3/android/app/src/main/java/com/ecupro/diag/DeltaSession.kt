package com.ecupro.diag

import android.app.Activity
import android.app.AlertDialog
import android.os.Handler
import android.os.SystemClock
import android.view.WindowManager
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.TextView

// One outstanding GATT write AND application ACK. Never retry a write/commit.
class DeltaSession(private val a:Activity,private val handler:Handler,
    private val write:(ByteArray)->Boolean,private val disconnect:()->Unit,
    private val finished:()->Unit){
    private var packets:List<DeltaPackage.Packet> = emptyList()
    private var index=0;private var ack=false;private var written=false;private var sent=0;private var total=0;private var started=0L
    private var dialog:AlertDialog?=null;private var label:TextView?=null;private var bar:ProgressBar?=null
    private var address="";private var target="";private var generation=0;private var keepScreen=false;private var sawDisconnect=false
    var active=false;private set
    var verifying=false;private set
    val expectedAddress:String? get()=if(active)address else null
    val transferring:Boolean get()=active&&!verifying
    private fun commit()=index==packets.lastIndex
    fun start(pkg:DeltaPackage,mtu:Int,addr:String,version:String){
        require(!active);packets=pkg.packets(mtu);index=0;sent=0;total=packets.sumOf{it.bytes.size};address=addr;target=version.removePrefix("v");started=SystemClock.elapsedRealtime();active=true;verifying=false;sawDisconnect=false;generation++
        val p=LinearLayout(a).apply{orientation=LinearLayout.VERTICAL;val d=(20*a.resources.displayMetrics.density).toInt();setPadding(d,d,d,d)}
        label=TextView(a).apply{text="Menyiapkan pembaruan…";textSize=16f};p.addView(label)
        bar=ProgressBar(a,null,android.R.attr.progressBarStyleHorizontal).apply{max=total;progress=0};p.addView(bar)
        p.addView(TextView(a).apply{text="Jangan melepas daya. Scanner harus terlepas dari ECU motor."})
        keepScreen=(a.window.attributes.flags and WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)!=0;a.window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        dialog=AlertDialog.Builder(a).setTitle("Firmware Update").setView(p).setCancelable(false).setNegativeButton("CANCEL",null).show()
        dialog?.getButton(AlertDialog.BUTTON_NEGATIVE)?.setOnClickListener{if(transferring&&!commit())fail("Dibatalkan; tidak ada retry otomatis.",true)}
        next()
    }
    private fun next(){if(!transferring)return;val p=packets[index];ack=false;written=false
        if(commit()){dialog?.getButton(AlertDialog.BUTTON_NEGATIVE)?.isEnabled=false;label?.text="Verifying flash and reboot…"}
        val g=++generation;val ok=try{write(p.bytes)}catch(_:Exception){false}
        if(!ok){if(commit())verifyLater() else fail("Pengiriman data gagal pada bagian $index",true);return}
        handler.postDelayed({if(transferring&&g==generation){if(commit())verifyLater()else fail("Timeout paket $index (${p.ack}); jangan retry otomatis",true)}},30000)
    }
    fun onWrite(status:Int){if(!transferring)return;if(status!=0){if(commit())verifyLater()else fail("Pengiriman data gagal ($status)",true);return};written=true;advance()}
    fun onNotify(msg:String){if(!transferring)return;if(msg.startsWith("!O:ERR:")||msg=="!O:ABORT"){fail(when(msg){"!O:ERR:DIAG_BUSY"->"Diagnostik masih aktif / antrean belum kosong. Lepas ECU dan coba setelah idle.";"!O:ERR:ROLLBACK"->"Firmware tidak mengizinkan OTA remote: konfigurasi rollback tidak tersedia.";"!O:ERR:BASE_STATE"->"Slot firmware aktif belum berstatus VALID. Periksa bootloader/rollback melalui USB.";"!O:ERR:ARM"->"Firmware lama memerlukan persiapan update melalui USB.";else->{android.util.Log.w("ECUPRO_UPDATE","Scanner update response: $msg");"Scanner menolak pembaruan. Hubungi dukungan ECUPRO."}},true);return};if(msg!=packets[index].ack){if(commit())verifyLater()else fail("Respons scanner tidak sesuai",true);return};ack=true;advance()}
    private fun advance(){if(!transferring||!ack||!written)return;sent+=packets[index].bytes.size;bar?.progress=sent
        val sec=((SystemClock.elapsedRealtime()-started)/1000.0).coerceAtLeast(.001);val speed=sent/sec/1024;val eta=((total-sent)/1024.0/speed).toInt()
        label?.text="${sent*100/total}% • $sent/$total B\n${"%.1f".format(speed)} KiB/s • ETA ${eta}s"
        if(commit())verifyLater()else{index++;next()}}
    private fun verifyLater(){if(!active||verifying)return;verifying=true;val g=++generation;label?.text="Menunggu scanner restart dan versi baru…";bar?.isIndeterminate=true;dialog?.getButton(AlertDialog.BUTTON_NEGATIVE)?.isEnabled=false
        handler.postDelayed({if(active&&verifying&&generation==g&&!sawDisconnect)disconnect()},3500)
        handler.postDelayed({if(active&&verifying&&generation==g)fail("Versi baru belum terverifikasi. Cek scanner; jangan retry otomatis.",false)},50000)
    }
    fun lost(){if(!active)return;sawDisconnect=true;if(verifying)return;if(commit())verifyLater()else fail("Koneksi terputus sebelum pembaruan selesai; firmware lama tidak ditimpa.",false)}
    fun version(addr:String,fw:String){if(active&&verifying&&addr==address&&fw.removePrefix("v")==target)end(true,"FW v$target terverifikasi pada scanner yang sama.")}
    fun stop(){if(active)end(false,"Aplikasi ditutup; periksa versi sebelum mencoba kembali.",false)}
    private fun fail(msg:String,close:Boolean){end(false,msg);if(close)disconnect()}
    private fun end(ok:Boolean,msg:String,popup:Boolean=true){active=false;verifying=false;generation++;dialog?.dismiss();dialog=null;label=null;bar=null;packets=emptyList();if(!keepScreen)a.window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);finished()
        if(popup&&!a.isFinishing&&!a.isDestroyed){val d=AlertDialog.Builder(a).setTitle(if(ok)"SUCCESS" else "FAILED / NOT VERIFIED").setMessage(msg).setPositiveButton("OK",null).show();d.getButton(AlertDialog.BUTTON_POSITIVE).setTextColor(if(ok)0xff16834b.toInt()else 0xffdc2626.toInt())}}
}
