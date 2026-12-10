package com.ecupro.diag

import android.content.Context
import android.net.ConnectivityManager
import android.util.AtomicFile
import android.util.Base64
import org.json.JSONObject
import java.io.ByteArrayOutputStream
import java.io.File
import java.net.URL
import javax.net.ssl.HttpsURLConnection
import java.security.KeyFactory
import java.security.Signature
import java.security.spec.X509EncodedKeySpec

/** Schema 1: ECM ID aliases only. Sensor/DTC decoders remain in Kotlin. */
class EcuDatabase(private val context:Context) {
    data class Loaded(val revision:Int,val profiles:Map<String,MutableList<String>>)
    data class Result(val db:Loaded,val status:String)
    private val cache=AtomicFile(File(context.filesDir,"ecu-db.signed.json"))
    private val max=768*1024
    @Suppress("DEPRECATION")
    private fun code()=context.packageManager.getPackageInfo(context.packageName,0).versionCode
    @Suppress("DEPRECATION")
    fun online():Boolean=try{(context.getSystemService(Context.CONNECTIVITY_SERVICE) as ConnectivityManager).activeNetworkInfo?.isConnected==true}catch(_:Exception){true}
    private fun verify(bytes:ByteArray):Loaded {
        require(bytes.size in 1..max){"Database terlalu besar"}
        val envelope=JSONObject(bytes.toString(Charsets.UTF_8))
        val payload=Base64.decode(envelope.getString("payload"),Base64.DEFAULT)
        val sig=Base64.decode(envelope.getString("signature"),Base64.DEFAULT)
        require(payload.size in 1..512*1024 && sig.size in 1..128)
        val key=KeyFactory.getInstance("EC").generatePublic(X509EncodedKeySpec(context.assets.open("update_public.der").use{it.readBytes()}))
        require(Signature.getInstance("SHA256withECDSA").run{initVerify(key);update(payload);verify(sig)}){"Signature database tidak valid"}
        val p=JSONObject(payload.toString(Charsets.UTF_8));val rev=p.getInt("revision")
        require(p.getInt("schema")==1 && p.getInt("minApkCode") in 1..code() && rev>0){"Database tidak kompatibel"}
        val a=p.getJSONArray("profiles");require(a.length() in 1..5000)
        val loaded=linkedMapOf<String,MutableList<String>>()
        for(i in 0 until a.length()) {val r=a.getJSONObject(i);val id=r.getString("ecmId");val name=r.getString("profile");require(id.matches(Regex("[A-F0-9]{10}"))&&name.isNotBlank()&&name.length<=256);loaded.getOrPut(id){mutableListOf()}.add(name)}
        return Loaded(rev,loaded)
    }
    private fun readLocal():Loaded?=try{verify(cache.readFully())}catch(_:Exception){null}
    private fun download():ByteArray {
        val c=URL(UpdateCenter.BASE_URL+"ecu-db/latest").openConnection() as HttpsURLConnection
        c.instanceFollowRedirects=false;c.connectTimeout=3500;c.readTimeout=3500
        try {require(c.responseCode==200){"HTTP ${c.responseCode}"};return c.inputStream.use{input->val out=ByteArrayOutputStream();val buf=ByteArray(8192);val deadline=android.os.SystemClock.elapsedRealtime()+8000;while(true){require(android.os.SystemClock.elapsedRealtime()<deadline){"Download timeout"};val n=input.read(buf);if(n<0)break;require(out.size()+n<=max);out.write(buf,0,n)};out.toByteArray()}}finally{c.disconnect()}
    }
    private fun write(bytes:ByteArray){val f=cache.startWrite();try{f.write(bytes);cache.finishWrite(f)}catch(e:Exception){cache.failWrite(f);throw e}}
    fun load(progress:(Int,String)->Unit):Result {
        progress(10,"Memeriksa database lokal…");val local=readLocal();progress(25,"Memeriksa koneksi internet…")
        if(!online()){requireNotNull(local){"Instalasi pertama memerlukan internet untuk download database ECU."};progress(80,"Offline · database lokal r${local.revision}");return Result(local,"Offline · DB r${local.revision}")}
        try{progress(40,"Cek database terbaru ke server…");val bytes=download();progress(70,"Verifikasi signature database…");val remote=verify(bytes)
            if(local!=null&&remote.revision<=local.revision){progress(90,"Database lokal r${local.revision} siap");return Result(local,if(remote.revision==local.revision)"DB r${local.revision} terbaru" else "DB r${local.revision} · downgrade ditolak")}
            progress(85,"Menyimpan database r${remote.revision}…");write(bytes);progress(95,"Memuat profil ECU…");return Result(remote,"DB r${remote.revision} siap")
        }catch(e:Exception){if(local==null)throw IllegalStateException("Database belum tersedia. Cek internet/server lalu coba lagi.",e);progress(90,"Server tidak tersedia / database ditolak · gunakan lokal");return Result(local,"DB r${local.revision} · lokal")}
    }
}
