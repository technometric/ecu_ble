package com.ecupro.diag

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.widget.*
import android.view.Gravity
import org.json.JSONObject
import java.net.URL
import javax.net.ssl.HttpsURLConnection
import java.security.MessageDigest
import java.security.KeyFactory
import java.security.Signature
import java.security.spec.X509EncodedKeySpec
import android.util.Base64
import java.io.File

// ECUPRO V0.6.2 verified update notifications. Use the server's update_public.der in assets.
class UpdateCenter(private val a:Activity, private val fw:()->String,
    private val badge:(Int)->Unit, private val canOffer:()->Boolean,
    private val startFirmware:(JSONObject,DeltaPackage)->Unit, private val cachedFw:()->Boolean) {
    companion object { const val BASE_URL="https://ecu.gardik.my.id/" }
    private var checking=false
    private var downloading=false
    private var manualRequested=false
    private var manifest:JSONObject?=null
    private var loading:AlertDialog?=null
    private var offerDialog:AlertDialog?=null
    private var disposed=false
    private fun alive()=!disposed&&!a.isFinishing&&!a.isDestroyed
    fun backgrounded(){manualRequested=false;loading?.dismiss();loading=null;offerDialog?.dismiss();offerDialog=null}
    fun dispose(){disposed=true;backgrounded();manifest=null}
    private fun hasApk(m:JSONObject)=m.optJSONObject("apk")?.let{UpdateAvailability.apk(it.optLong("versionCode"),code())}==true
    private fun hasFw(m:JSONObject)=m.optJSONObject("firmware")?.let{it.optString("format")=="EDP1"&&it.optString("baseVersion")==fw().removePrefix("v")&&it.optLong("minApkVersionCode")<=code()&&UpdateAvailability.firmware(it.optString("board"),it.optString("version"),fw())}==true
    private fun publishBadge(){if(alive()){val m=manifest;badge(if(m==null)0 else (if(hasApk(m))1 else 0)+(if(hasFw(m))1 else 0))}}
    fun firmwareChanged(){publishBadge();if(fw()!="--"&&manifest==null)refresh()}
    fun refresh(){request(false)}
    fun check(){request(true)}
    private fun dp(v:Int)=(v*a.resources.displayMetrics.density+.5f).toInt()
    private fun text(s:String,size:Float=15f,color:Int=0xff292442.toInt())=TextView(a).apply{text=s;textSize=size;setTextColor(color);setPadding(0,dp(5),0,dp(5))}
    private fun publicNotes(value:String):String = if(Regex("""(?i)\b(?:bluetooth(?:\s+low\s+energy)?|ble|gatt|nimble|esp32(?:[-_ ]?[a-z0-9]+)?|k[- ]?line|cccd|mtu)\b""").containsMatchIn(value)) "Peningkatan sistem dan kompatibilitas." else value
    private fun panel()=LinearLayout(a).apply{orientation=LinearLayout.VERTICAL;setPadding(dp(22),dp(12),dp(22),dp(20))}
    private fun show(title:String,body:String){if(alive()&&canOffer())AlertDialog.Builder(a).setTitle(title).setMessage(body).setPositiveButton("OK",null).show()}
    private fun get(path:String,max:Int):ByteArray {
        val base=URL(BASE_URL);val url=URL(base,path)
        require(url.protocol=="https" && url.host==base.host && url.port==base.port && url.userInfo==null)
        val c=url.openConnection() as HttpsURLConnection
        c.instanceFollowRedirects=false;c.connectTimeout=10000;c.readTimeout=15000
        try {require(c.responseCode==200){"HTTP ${c.responseCode}"};return c.inputStream.use{input->val out=java.io.ByteArrayOutputStream();val buf=ByteArray(8192);while(true){val n=input.read(buf);if(n<0)break;require(out.size()+n<=max){"File terlalu besar"};out.write(buf,0,n)};out.toByteArray()}}finally{c.disconnect()}
    }
    private fun verifiedManifest():JSONObject {
        val bytes=get("manifest.json",65536);val sig=get("manifest.sig",1024)
        val pub=a.assets.open("update_public.der").use{it.readBytes()}
        val key=KeyFactory.getInstance("EC").generatePublic(X509EncodedKeySpec(pub))
        require(Signature.getInstance("SHA256withECDSA").run{initVerify(key);update(bytes);verify(sig)}){"Signature manifest tidak valid"}
        return JSONObject(String(bytes,Charsets.UTF_8))
    }
    private fun code():Long {val p=a.packageManager.getPackageInfo(a.packageName,0);return if(Build.VERSION.SDK_INT>=28)p.longVersionCode else p.versionCode.toLong()}
    private fun request(manual:Boolean){
        if(!alive()||downloading)return
        if(manual&&!canOffer())return
        if(a.packageManager.checkPermission(android.Manifest.permission.INTERNET,a.packageName)!=android.content.pm.PackageManager.PERMISSION_GRANTED){if(manual)show("Update check failed","INTERNET permission belum terpasang.");return}
        if(manual){
            manualRequested=true
            if(loading==null)loading=AlertDialog.Builder(a).setTitle("Checking updates…").setView(ProgressBar(a)).setCancelable(false).show()
        }
        if(checking)return
        checking=true
        Thread {
            try {
                val m=verifiedManifest()
                a.runOnUiThread {
                    checking=false;loading?.dismiss();loading=null
                    val requested=manualRequested;manualRequested=false
                    if(alive()){manifest=m;publishBadge();if(requested&&canOffer())offer(m)}
                }
            } catch(e:Exception){
                a.runOnUiThread {
                    checking=false;loading?.dismiss();loading=null
                    val requested=manualRequested;manualRequested=false
                    // Keep the last verified manifest only in this activity. Offline is not "no update".
                    if(requested)show("Update check failed",e.message?:"Server tidak tersedia")
                    else android.util.Log.w("ECUPRO_UPDATE","Silent update check failed",e)
                }
            }
        }.start()
    }
    private fun offer(m:JSONObject){
        val apk=m.optJSONObject("apk");val firmware=m.optJSONObject("firmware");val hasApk=hasApk(m);val hasFw=hasFw(m)
        if(!hasApk&&!hasFw){show("Update Center",if(firmware!=null&&fw()!="--"&&UpdateAvailability.newer(firmware.optString("version"),fw())) "Firmware tersedia, tetapi base atau versi APK tidak kompatibel. Hubungi dukungan ECUPRO." else "Tidak ada update yang kompatibel terdeteksi.");return}
        val p=panel();p.addView(text("ECUPRO Update Center",14f,0xff51469b.toInt()))
        if(hasApk){p.addView(text("Application Update • v${apk!!.optString("version")}",17f));p.addView(text(publicNotes(apk.optString("changelog")),13f))}
        if(hasFw){p.addView(text("Scanner Firmware • ${fw()} → v${firmware!!.optString("version")}",17f));p.addView(text("Ukuran update: ${"%.1f".format(firmware.optLong("patchSize")/1024.0)} KiB • ${publicNotes(firmware.optString("changelog"))}",13f));if(cachedFw())p.addView(text("Versi terakhir yang terbaca; scanner akan memverifikasi kesesuaian sebelum pembaruan.",13f));p.addView(text(if(UpdateAvailability.newer(fw(),"0.9.4")) "Pembaruan langsung melalui aplikasi. Lepas ECU motor; gunakan scanner cadangan." else "Firmware lama: lepas ECU dan lakukan persiapan melalui USB satu kali terakhir.",13f))}
        val builder=AlertDialog.Builder(a).setTitle("Update Available").setView(p).setNegativeButton("LATER",null)
        if(hasApk)builder.setPositiveButton("UPDATE APK"){_,_->downloadApk(apk!!)}
        if(hasFw)builder.setNeutralButton("UPDATE FW"){_,_->AlertDialog.Builder(a).setTitle("Update Firmware?").setMessage(if(UpdateAvailability.newer(fw(),"0.9.4")) "Pastikan scanner cadangan, ECU motor dilepas, daya stabil. Pembaruan akan diverifikasi secara otomatis. Tidak ada retry otomatis." else "Pastikan scanner cadangan, ECU motor dilepas, daya stabil, dan persiapan update melalui USB sudah dilakukan. Tidak ada retry otomatis.").setNegativeButton("CANCEL",null).setPositiveButton("START"){_,_->downloadFirmware(firmware!!)}.show()}
        val d=builder.create();offerDialog=d;d.setOnDismissListener{if(offerDialog===d)offerDialog=null};d.show()
    }
    private fun downloadFirmware(entry:JSONObject){
        if(checking||downloading||!canOffer())return;downloading=true
        val p=panel();p.addView(text("Mengunduh dan memeriksa pembaruan…"));p.addView(ProgressBar(a,null,android.R.attr.progressBarStyleHorizontal).apply{isIndeterminate=true});val d=AlertDialog.Builder(a).setTitle("Firmware Update").setView(p).setCancelable(false).show();loading=d
        Thread{try{val b=get(entry.getString("url"),0x140000);val hash=MessageDigest.getInstance("SHA-256").digest(b).joinToString(""){"%02x".format(it.toInt() and 255)};require(hash==entry.getString("sha256")&&b.size==entry.getInt("patchSize")){"Delta SHA256/size mismatch"};val pkg=DeltaPackage.parse(b,entry.getString("version"),entry.getString("baseSha256"),entry.getInt("baseSize"),entry.getString("targetSha256"),entry.getInt("targetSize"))
            a.runOnUiThread{downloading=false;d.dismiss();if(loading===d)loading=null;if(alive()&&canOffer()){try{require(entry.getString("baseVersion")==fw().removePrefix("v")){"Versi firmware berubah atau scanner terputus"};startFirmware(entry,pkg)}catch(e:Exception){show("FAILED",e.message?:"OTA tidak dapat dimulai")}}}
        }catch(e:Exception){a.runOnUiThread{downloading=false;d.dismiss();if(loading===d)loading=null;show("FAILED",e.message?:"Download delta gagal")}}}.start()
    }
    private fun downloadApk(apk:JSONObject){
        if(Build.VERSION.SDK_INT>=26&&!a.packageManager.canRequestPackageInstalls()){show("Izin instalasi diperlukan","Aktifkan Allow from this source untuk ECUPRO, lalu cek update kembali.");a.startActivity(Intent(android.provider.Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,Uri.parse("package:${a.packageName}")));return}
        if(checking||downloading||!canOffer())return;downloading=true
        val p=panel();p.addView(text("Downloading and verifying APK…"));p.addView(ProgressBar(a,null,android.R.attr.progressBarStyleHorizontal).apply{isIndeterminate=true});val d=AlertDialog.Builder(a).setTitle("Application Update").setView(p).setCancelable(false).show();loading=d
        Thread{try{val b=get(apk.getString("url"),64*1024*1024);val hash=MessageDigest.getInstance("SHA-256").digest(b).joinToString(""){"%02x".format(it.toInt() and 255)};require(hash.equals(apk.getString("sha256"),true)){"SHA256 tidak cocok"};val dir=File(a.cacheDir,"updates").apply{mkdirs()};val file=File(dir,"ecupro.apk");file.writeBytes(b)
            val info=a.packageManager.getPackageArchiveInfo(file.absolutePath,0)?:error("APK invalid");require(info.packageName==a.packageName){"Package tidak cocok"};val incoming=if(Build.VERSION.SDK_INT>=28)info.longVersionCode else info.versionCode.toLong();require(incoming==apk.getLong("versionCode")&&incoming>code()){"Version code tidak cocok"}
            a.runOnUiThread{downloading=false;d.dismiss();if(loading===d)loading=null;if(alive()&&canOffer()){try{val uri=Uri.parse("content://${a.packageName}.updates/ecupro.apk");a.startActivity(Intent(Intent.ACTION_VIEW).setDataAndType(uri,"application/vnd.android.package-archive").addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION))}catch(e:Exception){show("FAILED",e.message?:"Installer tidak tersedia")}}}
        }catch(e:Exception){a.runOnUiThread{downloading=false;d.dismiss();if(loading===d)loading=null;show("FAILED",e.message?:"Download gagal")}}}.start()
    }
}
