package com.ecupro.diag

import android.Manifest
import android.app.Activity
import android.app.AlertDialog
import android.bluetooth.*
import android.bluetooth.le.*
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.os.*
import android.view.View
import android.view.WindowManager
import android.widget.*
import org.json.JSONArray
import java.util.UUID
import java.util.Locale

@Suppress("DEPRECATION", "MissingPermission")
class MainActivity : Activity() {
    private val handler=Handler(Looper.getMainLooper())
    private val service=UUID.fromString(HondaDiag.SERVICE)
    private val writeId=UUID.fromString(HondaDiag.WRITE)
    private val notifyId=UUID.fromString(HondaDiag.NOTIFY)
    private var gatt:BluetoothGatt?=null
    private var writer:BluetoothGattCharacteristic?=null
    private var scanning=false
    private var running=false
    private var ready=false
    private var live=false
    private var busy=false
    private var primary:Int?=null
    private var original=false
    private var lastFrame=0L
    private var connectedAt=0L
    private var gattReady=false
    private var gattStage="IDLE"
    private var scanAttempts=0
    private var scanStarted=0L
    private var nextScanAt=0L
    private var writeStarted=0L
    private var autoAttempts=0
    private val autoRetry=AutoRetry()
    private var deviceName="ESP32"
    private var profileName="ECM ID belum terverifikasi"
    private lateinit var status:TextView
    private lateinit var profile:TextView
    private lateinit var footer:TextView
    private lateinit var start:Button
    private lateinit var dtc:Button
    private lateinit var printButton:Button
    private lateinit var printers:ReceiptPrinter
    private lateinit var highlights:GridLayout
    private lateinit var parameters:GridLayout
    private val cells=linkedMapOf<String,TextView>()
    private val profiles=mutableMapOf<String,MutableList<String>>()
    private val writes=ArrayDeque<String>()
    private val codes=linkedSetOf<String>()
    private var dtcDialog:AlertDialog?=null
    private var dtcSeen=false
    private var dtcReading=false
    private var dtcSession=0
    private val dtcPages=linkedSetOf<String>()
    private val manager get()=getSystemService(BLUETOOTH_SERVICE) as BluetoothManager
    private val adapter get()=manager.adapter
    private fun dp(n:Int)=(n*resources.displayMetrics.density+0.5f).toInt()
    private fun rounded(color:String,r:Int)=GradientDrawable().apply{setColor(Color.parseColor(color));cornerRadius=dp(r).toFloat()}
    private val high=listOf("rpm","tps_deg","ect_c","battery_v")
    private val labels=mapOf(
        "rpm" to "Engine RPM", "tps_deg" to "Throttle Position", "ect_c" to "Engine Coolant Temp", "battery_v" to "Voltage Battery",
        "tps_v" to "Throttle Position Volt", "ect_v" to "Sensor ECT Volt", "iat_v" to "Sensor IAT Volt", "iat_c" to "Intake Air Temp",
        "map_v" to "MAP Sensor Volt", "map_raw" to "MAP Sensor (raw)", "speed_raw" to "Vehicle Speed Sensor", "injection_ms" to "Injection Duration",
        "ignition_deg" to "Ignition Timing", "mode" to "Mode", "o2" to "Oxygen Sensor O2", "o2_v" to "Oxygen Sensor O2 Volt", "fuel_trim_ratio" to "Short Term Fuel Trim", "afr_est" to "Air Fuel Ratio",
        "bas" to "Bank Angle Sensor", "ssw" to "Side Stand Switch", "starter" to "Starter Switch", "gear" to "Gear Status", "pump" to "Fuel Pump", "fan" to "Fan",
        "ap1_v" to "AP1 Volt", "ap2_v" to "AP2 Volt", "ap1_deg" to "AP1 Position", "ap2_deg" to "AP2 Position", "tp1_v" to "TP1 Volt", "tp2_v" to "TP2 Volt", "tp1_deg" to "TP1 Position", "tp2_deg" to "TP2 Position")
    override fun onCreate(state:Bundle?) {
        super.onCreate(state)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        setContentView(R.layout.activity_main)
        @Suppress("DEPRECATION")
        val appVersion = packageManager.getPackageInfo(packageName, 0).versionName ?: "?"
        findViewById<TextView>(R.id.app_version).text = "v$appVersion"
        status=findViewById(R.id.status);profile=findViewById(R.id.profile);footer=findViewById(R.id.footer);start=findViewById(R.id.live);dtc=findViewById(R.id.dtc);printButton=findViewById(R.id.print_receipt)
        printers=ReceiptPrinter(this)
        highlights=findViewById(R.id.highlights);parameters=findViewById(R.id.parameters)
        findViewById<View>(R.id.header).background=rounded("#20254E",12)
        if(Build.VERSION.SDK_INT>=35) findViewById<View>(R.id.root).setOnApplyWindowInsetsListener { v,insets ->
            val x=insets.getInsets(android.view.WindowInsets.Type.systemBars());v.setPadding(dp(8)+x.left,dp(8)+x.top,dp(8)+x.right,dp(8)+x.bottom);insets }
        val arr=JSONArray(assets.open("ecu_profiles.json").bufferedReader().use{it.readText()})
        for(i in 0 until arr.length()){val row=arr.getJSONObject(i);profiles.getOrPut(row.getString("ecmId")){mutableListOf()}.add(row.getString("profile"))}
        resetCells()
        footer.text="ECUPRO v$appVersion • Read only"
        start.setOnClickListener {
            if(live){send("HENTI");live=false;start.text="Start Live";status.text="Live berhenti • nilai terakhir";footer.text="HOLD • bukan data realtime"}
            else {if(send("LIVE")){live=true;start.text="Stop Live";lastFrame=SystemClock.elapsedRealtime();status.text="Menunggu live data…"}}
        }
        dtc.setOnClickListener { showDtc() }
        printButton.setOnClickListener { showPrint() }
    }
    override fun onDestroy(){printers.close();super.onDestroy()}
    override fun onStart(){super.onStart();running=true;nextScanAt=0;scanAttempts=0;handler.removeCallbacks(watchdog);handler.post(watchdog);checkPermissions()}
    override fun onStop(){running=false;handler.removeCallbacksAndMessages(null);stopScan();if(gatt!=null && allowed()){if(live && !busy) writer?.let{it.value="HENTI".toByteArray();gatt?.writeCharacteristic(it)};gatt?.disconnect()};closeConnection();super.onStop()}
    private fun allowed()=permissions().all{checkSelfPermission(it)==PackageManager.PERMISSION_GRANTED}
    private fun permissions()=if(Build.VERSION.SDK_INT>=31) arrayOf(Manifest.permission.BLUETOOTH_SCAN,Manifest.permission.BLUETOOTH_CONNECT) else arrayOf(Manifest.permission.ACCESS_FINE_LOCATION)
    private fun checkPermissions(){if(!allowed())requestPermissions(permissions(),10) else beginScan()}
    override fun onRequestPermissionsResult(requestCode:Int,permissions:Array<String>,grantResults:IntArray){super.onRequestPermissionsResult(requestCode,permissions,grantResults);if(requestCode==10){if(allowed())beginScan() else status.text="Izin koneksi diperlukan"}}
    private fun beginScan(){
        if(!running||scanning||gatt!=null||!allowed()||SystemClock.elapsedRealtime()<nextScanAt)return
        if(adapter==null){status.text="Koneksi nirkabel tidak tersedia";return}
        if(!adapter.isEnabled){status.text="Aktifkan koneksi perangkat";return}
        val scanner=adapter.bluetoothLeScanner ?: run {
            status.text="Menunggu perangkat tersedia…";nextScanAt=SystemClock.elapsedRealtime()+3000;return
        }
        scanAttempts++
        status.text="Mencari perangkat (#$scanAttempts)…";scanning=true;scanStarted=SystemClock.elapsedRealtime()
        android.util.Log.d("ECUPRO_BT","SCAN START #$scanAttempts (software UUID/name filter)")
        try {
            scanner.startScan(null,ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build(),scanCallback)
        } catch(e:Exception) {
            stopScan();nextScanAt=SystemClock.elapsedRealtime()+5000
            android.util.Log.w("ECUPRO_BT","SCAN START failed",e)
            status.text="Pencarian gagal • ulang otomatis"
        }
    }
    private fun stopScan(){if(scanning && allowed()){try{adapter?.bluetoothLeScanner?.stopScan(scanCallback)}catch(_:Exception){}};scanning=false}
    private val scanCallback=object:ScanCallback(){override fun onScanResult(type:Int,result:ScanResult){handler.post{
        if(!running||!scanning||gatt!=null)return@post
        val name=result.scanRecord?.deviceName?:try{result.device.name.orEmpty()}catch(_:SecurityException){""}
        val hasService=result.scanRecord?.serviceUuids?.contains(ParcelUuid(service))==true
        if(name!="ECUPRO-DEV"&&name!="ANALIST_PRO"&&!hasService)return@post
        android.util.Log.d("ECUPRO_BT","Found name=$name address=${result.device.address} service=$hasService rssi=${result.rssi}")
        stopScan();gattStage="CONNECT";original=name=="ANALIST_PRO";deviceName=name.ifBlank { "ECUPRO-DEV" };status.text="Menghubungkan perangkat…";connectedAt=SystemClock.elapsedRealtime()
        try{gatt=result.device.connectGatt(this@MainActivity,false,callback,BluetoothDevice.TRANSPORT_LE)}catch(e:Exception){nextScanAt=SystemClock.elapsedRealtime()+2000;status.text="Koneksi gagal • ulang otomatis"}
    }};override fun onScanFailed(errorCode:Int){handler.post{if(!running||!scanning)return@post;stopScan();nextScanAt=SystemClock.elapsedRealtime()+if(errorCode==6) 30000 else 5000;android.util.Log.w("ECUPRO_BT","SCAN FAILED code=$errorCode attempt=$scanAttempts");status.text="Pencarian gagal ($errorCode) • ulang otomatis"}}}
    private val callback=object:BluetoothGattCallback(){
        override fun onConnectionStateChange(g:BluetoothGatt,s:Int,newState:Int){handler.post{
            if(g!==gatt)return@post
            android.util.Log.d("ECUPRO_BT","GATT status=$s state=$newState stage=$gattStage")
            if(s==BluetoothGatt.GATT_SUCCESS&&newState==BluetoothProfile.STATE_CONNECTED){
                status.text="Menyiapkan koneksi…";gattStage="DISCOVERY";connectedAt=SystemClock.elapsedRealtime()
                handler.postDelayed({if(g===gatt && gattStage=="DISCOVERY"){
                    val ok=g.discoverServices();android.util.Log.d("ECUPRO_BT","discoverServices=$ok")
                    if(!ok)fail(g,"Identifikasi perangkat gagal")
                }},400)
            }else fail(g,"Perangkat terputus ($s/$newState)")
        }}
        override fun onServicesDiscovered(g:BluetoothGatt,s:Int){handler.post{
            if(g!==gatt||gattStage!="DISCOVERY")return@post
            android.util.Log.d("ECUPRO_BT","Services status=$s UUIDs=${g.services.map{it.uuid}}")
            if(s!=0){fail(g,"Layanan perangkat gagal ($s)");return@post}
            val svc=g.getService(service);writer=svc?.getCharacteristic(writeId);val notify=svc?.getCharacteristic(notifyId)
            android.util.Log.d("ECUPRO_BT","Characteristics=${svc?.characteristics?.map{it.uuid}}")
            if(writer==null||notify==null){fail(g,"Layanan perangkat tidak tersedia");return@post}
            gattStage="MTU";connectedAt=SystemClock.elapsedRealtime()
            val ok=g.requestMtu(247);android.util.Log.d("ECUPRO_BT","requestMtu(247)=$ok")
            if(!ok)fail(g,"Permintaan MTU gagal")
        }}
        override fun onMtuChanged(g:BluetoothGatt,mtu:Int,s:Int){handler.post{
            if(g!==gatt)return@post
            android.util.Log.d("ECUPRO_BT","MTU=$mtu status=$s stage=$gattStage")
            if(gattStage!="MTU")return@post
            if(s!=0||mtu<64){fail(g,"MTU tidak mencukupi ($mtu/$s)");return@post}
            val ch=g.getService(service)?.getCharacteristic(notifyId)
            val desc=ch?.getDescriptor(UUID.fromString("00002902-0000-1000-8000-00805f9b34fb"))
            if(ch==null||desc==null){fail(g,"Karakteristik/CCCD tidak tersedia");return@post}
            val local=g.setCharacteristicNotification(ch,true)
            android.util.Log.d("ECUPRO_BT","setNotification=$local")
            if(!local){fail(g,"Konfigurasi penerimaan gagal");return@post}
            gattStage="CCCD";connectedAt=SystemClock.elapsedRealtime()
            desc.value=BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
            val ok=g.writeDescriptor(desc);android.util.Log.d("ECUPRO_BT","writeCCCD=$ok")
            if(!ok)fail(g,"Penulisan CCCD gagal")
        }}
        override fun onDescriptorWrite(g:BluetoothGatt,d:BluetoothGattDescriptor,s:Int){handler.post{
            if(g!==gatt||gattStage!="CCCD"||d.uuid!=UUID.fromString("00002902-0000-1000-8000-00805f9b34fb"))return@post
            android.util.Log.d("ECUPRO_BT","CCCD status=$s")
            if(s!=0){fail(g,"Konfigurasi penerimaan gagal ($s)");return@post}
            gattStage="READY";gattReady=true;autoAttempts=0
            if(original){ready=true;start.isEnabled=true;dtc.isEnabled=true;status.text="Perangkat terhubung";profile.text="ECM belum teridentifikasi"}
            else {autoRetry.scheduleNow(SystemClock.elapsedRealtime());tryAuto()}
        }}
        override fun onCharacteristicWrite(g:BluetoothGatt,c:BluetoothGattCharacteristic,s:Int){handler.post{if(g!==gatt)return@post;busy=false;writeStarted=0;if(s!=0){writes.clear();fail(g,"Command gagal ($s)")}else flushWrites()}}
        override fun onCharacteristicChanged(g:BluetoothGatt,c:BluetoothGattCharacteristic){val data=c.value.copyOf();handler.post{if(g===gatt&&c.uuid==notifyId)receive(data)}}
        override fun onCharacteristicChanged(g:BluetoothGatt,c:BluetoothGattCharacteristic,value:ByteArray){val data=value.copyOf();handler.post{if(g===gatt&&c.uuid==notifyId)receive(data)}}
    }
    private fun fail(g:BluetoothGatt,reason:String){if(g!==gatt)return;android.util.Log.w("ECUPRO_BT","stage=$gattStage reason=$reason");closeConnection();nextScanAt=SystemClock.elapsedRealtime()+2000;status.text="$reason • reconnect otomatis";profile.text="ECM belum teridentifikasi";footer.text="Perangkat terputus";resetCells()}
    private fun tryAuto(){
        if(!running||!gattReady||original||ready||busy||writes.isNotEmpty())return
        val now=SystemClock.elapsedRealtime()
        if(!autoRetry.canSend(now))return
        autoAttempts++
        status.text="Mencari ECU (#$autoAttempts)…"
        footer.text="AUTO • menunggu respons ECU"
        autoRetry.sent(now)
        if(!send("AUTO"))autoRetry.failed(now)
    }
    private fun ecuUnavailable(reason:String){
        ready=false;live=false;start.isEnabled=false;dtc.isEnabled=false;start.text="Start Live"
        primary=null;profileName="ECM ID belum terverifikasi";profile.text="ECM belum teridentifikasi";resetCells()
        status.text="$reason • retry otomatis"
        footer.text="AUTO • ulang dalam 2,5 detik"
        autoRetry.failed(SystemClock.elapsedRealtime())
    }
    private fun closeConnection(){printButton.isEnabled=false;codes.clear();dtcSeen=false;dtcReading=false;dtcSession++;try{gatt?.close()}catch(_:Exception){};gatt=null;writer=null;gattReady=false;gattStage="IDLE";autoRetry.cancel();autoAttempts=0;writes.clear();busy=false;writeStarted=0;ready=false;live=false;start.isEnabled=false;start.text="Start Live";dtc.isEnabled=false;primary=null;profileName="ECM ID belum terverifikasi";dtcDialog?.dismiss()}
    private fun send(command:String):Boolean{if(!gattReady||writer==null||gatt==null||!allowed())return false;writes.addLast(command);flushWrites();return gatt!=null}
    private fun flushWrites(){if(busy||writes.isEmpty())return;val g=gatt?:return;val w=writer?:return;w.writeType=BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT;val command=writes.removeFirst();android.util.Log.d("ECUPRO_TX",command);w.value=command.toByteArray(Charsets.US_ASCII);busy=true;writeStarted=SystemClock.elapsedRealtime();if(!g.writeCharacteristic(w)){busy=false;writes.clear();fail(g,"Pengiriman perintah gagal")}}
    private fun resetCells(){printButton.isEnabled=false;codes.clear();dtcSeen=false;dtcReading=false;dtcSession++;cells.clear();highlights.removeAllViews();parameters.removeAllViews();high.forEach{cell(it,true).text="—"}}
    private fun cell(key:String,major:Boolean=false):TextView=cells.getOrPut(key){
        val grid=if(major)highlights else parameters;val item=layoutInflater.inflate(R.layout.item_parameter,grid,false)
        item.background=rounded(if(major)"#FFFFFF" else "#E8E7F5",8)
        val pos=grid.childCount;item.layoutParams=GridLayout.LayoutParams(GridLayout.spec(pos/2),GridLayout.spec(pos%2,1f)).apply{width=0;height=if(major)dp(66) else android.view.ViewGroup.LayoutParams.WRAP_CONTENT;setMargins(dp(2),dp(2),dp(2),dp(2))}
        item.findViewById<TextView>(R.id.label).text=labels[key]?:key
        val value=item.findViewById<TextView>(R.id.value);if(major)value.textSize=25f
        value.text="—";grid.addView(item);value
    }
    private fun format(key:String,v:Double):String{val (digits,unit)=when(key){"rpm"->0 to "";"battery_v"->1 to "V";"ect_c","iat_c"->1 to "°C";"injection_ms"->5 to "ms";"speed_raw"->0 to "km/h";"o2_v"->4 to "V";"o2","fuel_trim_ratio","afr_est"->4 to "";else->when{key.endsWith("_v")->5 to "V";key.endsWith("_deg")->1 to "°";else->0 to ""}};return String.format(Locale.US,"%.${digits}f",v)+if(unit.isEmpty())"" else " $unit"}
    private fun receive(b:ByteArray){if(b.isEmpty())return;android.util.Log.d("ECUPRO_RX",b.joinToString(" "){"%02X".format(it.toInt() and 255)})
        if(b[0]==33.toByte()) {
            val msg=b.toString(Charsets.US_ASCII)
            if(msg.startsWith("!DTC_END:")){
                if(!dtcReading)return
                dtcReading=false; start.isEnabled=ready; dtc.isEnabled=ready
                val n=dtcPages.size
                dtcSeen=n==5 && msg.substringAfter(":").toIntOrNull()==5
                val result="Halaman valid: $n/5 (cakupan terbatas).\n"+if(codes.isEmpty()) "Tidak ada kode pada halaman yang diterima; bukan konfirmasi bebas DTC." else codes.joinToString("\n") { DtcDiag.describe(it) }
                dtcDialog?.setMessage(result); return
            }
            when(b.toString(Charsets.US_ASCII)){
            "!INIT_OK"->status.text="ECU merespons • identifikasi…"
            "!INIT_FAIL"->if(!original)ecuUnavailable("init ECU gagal") else status.text="Inisialisasi ECU gagal"
            "!NO_TABLE"->if(!original)ecuUnavailable("Data ECU belum ditemukan") else status.text="Data ECU belum ditemukan"
            "!ECU_LOST"->if(!original)ecuUnavailable("ECU terputus") else status.text="ECU terputus"
            "!READY"->{autoRetry.cancel();autoAttempts=0;ready=true;start.isEnabled=true;dtc.isEnabled=true;status.text="ECU siap";footer.text="Snapshot • belum live"}
            "!LIVE"->status.text="Live diagnostic"
            "!STOP"->{live=false;start.text="Start Live";footer.text="HOLD • nilai terakhir"}
            "!DTC_BEGIN"->{dtcReading=true; dtcPages.clear(); codes.clear(); dtcSeen=false}
            "!DTC_NOT_READY"->{dtcReading=false; start.isEnabled=ready; dtc.isEnabled=ready; dtcDialog?.setMessage("ECU belum siap")}
            "!DTC_PENDING"->dtcDialog?.setMessage("Request DTC K-Line belum tervalidasi pada firmware baru. Gunakan perangkat asli untuk pengujian DTC.")
        };return}
        HondaDiag.ecuId(b)?.let{id->profileName=(profiles[id]?.distinct()?.joinToString(" / ")?:"ECU tidak dikenal")+"\nECM ID: $id";profile.text=profileName;return}
        val sample=HondaDiag.decode(b)
        if(sample!=null){
            if(sample.table in listOf(0x10,0x11,0x13,0x16,0x17)&&primary!=sample.table){if(primary!=null)resetCells();primary=sample.table;profile.text=profileName;android.util.Log.d("ECUPRO_RX","Primary table %02X".format(sample.table))}
            sample.values.forEach{(k,v)->cell(k,k in high).text=format(k,v)}
            if(sample.table==0x16)sample.values["tp1_deg"]?.let{cell("tps_deg",true).text=format("tps_deg",it)}
            if(sample.table==0xd1) listOf("bas","ssw","starter","gear","pump","fan").forEach{k->if(k in cells && k !in sample.flags) cells[k]?.text="—"}
            sample.flags.forEach{(k,v)->if(k in labels && !(primary==0x17 && k=="gear"))cell(k,k in high).text=if(v=="duplicate mismatch")"—" else v}
            printButton.isEnabled=true;lastFrame=SystemClock.elapsedRealtime();if(live){status.text="Live diagnostic";footer.text="LIVE • frame valid"};return
        }
        if(dtcReading || (original && dtcDialog?.isShowing==true)) {
            val page=DtcDiag.decode(b) ?: return
            if(!original && page.page !in 1..(if(page.service==0x73)2 else 3))return
            dtcPages.add("%02X/%02X".format(page.service,page.page))
            codes.addAll(page.codes)
            dtcDialog?.setMessage("Halaman valid: ${dtcPages.size}\n"+codes.joinToString("\n") { DtcDiag.describe(it) })
        }
    }
    private fun showPrint(){
        if(!printButton.isEnabled || cells.values.none{it.text.toString()!="—"})return
        val now=SystemClock.elapsedRealtime()
        val mode=if(live && now-lastFrame<=3000) "LIVE snapshot" else "HOLD / nilai terakhir"
        val ordered=(high+labels.keys).distinct().filter{it in cells}
        val rows=ordered.map{k -> (labels[k]?:k) to (cells[k]?.text?.toString()?.ifBlank{"—"}?:"—")}
        val report=ReceiptFormat.render(profileName,mode,rows,java.util.Date(),
            codes.map { DtcDiag.describe(it) },dtcSeen)
        printers.choose(report)
    }
    private fun showDtc(){
        if(!ready || dtcReading)return
        if(live){send("HENTI");live=false;start.text="Start Live"}
        codes.clear();dtcPages.clear();dtcSeen=false;dtcReading=true
        val session=++dtcSession
        start.isEnabled=false;dtc.isEnabled=false
        dtcDialog=AlertDialog.Builder(this).setTitle("Diagnostic Trouble Codes").setMessage("Membaca DTC…").setPositiveButton("Tutup",null).create()
        dtcDialog?.show();send("DTC")
        handler.postDelayed({if(session==dtcSession && dtcReading){dtcReading=false;start.isEnabled=ready;dtc.isEnabled=ready;dtcDialog?.setMessage("Pembacaan belum lengkap (${dtcPages.size} halaman).\n"+codes.joinToString("\n") { DtcDiag.describe(it) })}},8000)
    }
    private val watchdog=object:Runnable{override fun run(){
        if(!running)return
        val now=SystemClock.elapsedRealtime()
        try { if(allowed()){
            if(scanning && now-scanStarted>=12000){
                android.util.Log.d("ECUPRO_BT","SCAN TIMEOUT #$scanAttempts; retry in 3000 ms")
                stopScan();nextScanAt=now+3000;status.text="Perangkat belum ditemukan (#$scanAttempts) • ulang otomatis"
            }
            if(gatt==null && !scanning)beginScan()
            if(gatt!=null && !gattReady && now-connectedAt>=20000)gatt?.let{fail(it,"Koneksi timeout ($gattStage)")}
            if(gatt!=null && busy && now-writeStarted>=5000)gatt?.let{fail(it,"Perintah timeout")}
            if(gattReady && !original && !ready){
                if(autoRetry.timedOut(now))ecuUnavailable("timeout respons AUTO")
                tryAuto()
            }
            if(live && now-lastFrame>3000)footer.text="STALE • belum ada frame baru"
            if(live && !original && now-lastFrame>=8000){send("HENTI");ecuUnavailable("live data timeout")}
        } } catch(e:Exception) {
            android.util.Log.e("ECUPRO_BT","WATCHDOG error",e)
            stopScan();gatt?.let{fail(it,"Koneksi gagal")};nextScanAt=SystemClock.elapsedRealtime()+5000
        } finally { if(running)handler.postDelayed(this,250) }
    }}
}
