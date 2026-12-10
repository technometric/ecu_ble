package com.ecupro.diag

import android.app.Activity
import android.app.AlertDialog
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothManager
import android.os.Handler
import android.os.Looper
import android.widget.Toast
import com.sunmi.peripheral.printer.InnerPrinterCallback
import com.sunmi.peripheral.printer.InnerPrinterManager
import com.sunmi.peripheral.printer.SunmiPrinterService
import java.util.UUID
import java.util.concurrent.Executors

/** Both transports operate on an immutable receipt, independently of the ECU link. */
@Suppress("MissingPermission")
class ReceiptPrinter(private val activity:Activity) {
    private val main=Handler(Looper.getMainLooper())
    private val worker=Executors.newSingleThreadExecutor()
    private val timer=Executors.newSingleThreadScheduledExecutor()
    @Volatile private var closed=false
    @Volatile private var sunmi:SunmiPrinterService?=null
    private var bound=false
    private var busy=false
    private val callback=object:InnerPrinterCallback(){
        override fun onConnected(service:SunmiPrinterService?){sunmi=service}
        override fun onDisconnected(){sunmi=null}
    }
    init { try{bound=InnerPrinterManager.getInstance().bindService(activity,callback)}catch(e:Exception){android.util.Log.w("ECUPRO_PRINT","Internal printer unavailable",e)} }
    fun choose(report:String){
        if(busy||closed)return
        val items=arrayOf("Printer internal SUNMI","Printer eksternal (terhubung)")
        AlertDialog.Builder(activity).setTitle("Cetak hasil diagnostik")
            .setItems(items){_,which->if(which==0)printSunmi(report)else chooseSpp(report)}
            .setNegativeButton("Batal",null).show()
    }
    private fun toast(text:String){if(!closed)Toast.makeText(activity,text,Toast.LENGTH_LONG).show()}
    private fun runPrint(action:()->Unit){
        if(busy||closed)return
        busy=true
        worker.execute{
            val result=try{action();"Data dikirim ke printer. Periksa hasil cetak."}catch(e:Exception){android.util.Log.w("ECUPRO_PRINT","Print failed",e);"Cetak gagal. Periksa printer dan coba kembali."}
            main.post{busy=false;toast(result)}
        }
    }
    private fun printSunmi(report:String){
        val service=sunmi
        if(service==null){toast("Printer internal belum terhubung. Coba ulang atau pilih printer eksternal.");return}
        runPrint{
            service.printerInit(null)
            service.printText(report,null)
            service.lineWrap(3,null)
        }
    }
    private fun chooseSpp(report:String){
        try{
            val adapter=(activity.getSystemService(Activity.BLUETOOTH_SERVICE) as BluetoothManager).adapter
            if(adapter==null||!adapter.isEnabled){toast("Aktifkan koneksi printer dahulu.");return}
            val devices=adapter.bondedDevices.filter{it.type!=BluetoothDevice.DEVICE_TYPE_LE && it.name !in listOf("ECUPRO-DEV","ANALIST_PRO")}.sortedBy{it.name?:it.address}
            if(devices.isEmpty()){toast("Hubungkan printer melalui pengaturan Android dahulu.");return}
            AlertDialog.Builder(activity).setTitle("Pilih printer yang sudah terhubung")
                .setItems(devices.map{"${it.name?:"Printer"}\n${it.address}"}.toTypedArray()){_,which->
                    val d=devices[which]
                    runPrint{
                        val socket=d.createRfcommSocketToServiceRecord(UUID.fromString("00001101-0000-1000-8000-00805F9B34FB"))
                        socket.use{
                            val deadline=timer.schedule({try{socket.close()}catch(_:Exception){}},15,java.util.concurrent.TimeUnit.SECONDS)
                            try{socket.connect();socket.outputStream.write(ReceiptFormat.escPos(report));socket.outputStream.flush()}finally{deadline.cancel(false)}
                        }
                    }
                }.setNegativeButton("Batal",null).show()
        }catch(e:Exception){android.util.Log.w("ECUPRO_PRINT","Printer selection failed",e);toast("Printer tidak tersedia.")}
    }
    fun close(){closed=true;try{if(bound)InnerPrinterManager.getInstance().unBindService(activity,callback)}catch(_:Exception){};worker.shutdown();timer.shutdown()}
}
