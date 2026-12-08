package com.ecupro.diag
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.security.MessageDigest
import java.security.PublicKey
import java.security.Signature
// Transport foundation: implement a separate BLE characteristic, acknowledged writes,
// exclusive scanner maintenance mode and disconnect/timeout abort before enabling.
class BleOtaBase(private val transport:Transport){
    interface Transport {
        fun begin(size:Int,digest:ByteArray,signature:ByteArray):Boolean
        fun write(packet:ByteArray):Int // scanner's cumulative bytes committed, not GATT ACK
        fun finish():Boolean
        fun abort()
    }
    fun transfer(image:ByteArray,signature:ByteArray,key:PublicKey,mtu:Int,progress:(Int,Int)->Unit){
        require(image.isNotEmpty()&&mtu>=23)
        require(Signature.getInstance("SHA256withECDSA").run{initVerify(key);update(image);verify(signature)})
        val digest=MessageDigest.getInstance("SHA-256").digest(image)
        val chunk=minOf(mtu-7,240);var offset=0
        try {check(transport.begin(image.size,digest,signature));while(offset<image.size){val n=minOf(chunk,image.size-offset);val packet=ByteBuffer.allocate(n+4).order(ByteOrder.LITTLE_ENDIAN).putInt(offset).put(image,offset,n).array();check(transport.write(packet)==offset+n){"OTA ACK offset mismatch"};offset+=n;progress(offset,image.size)};check(transport.finish())}catch(e:Exception){transport.abort();throw e}
    }
}
