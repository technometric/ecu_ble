package com.ecupro.diag

import java.nio.ByteBuffer
import java.nio.ByteOrder

// EDP1 server package. The ESP32 independently verifies the signed ticket and reconstructed image.
class DeltaPackage(val ticket:ByteArray,val operations:List<Op>,val targetSize:Int) {
    data class Op(val src:Int,val len:Int,val data:ByteArray?)
    data class Packet(val bytes:ByteArray,val ack:String)
    fun packets(mtu:Int):List<Packet>{
        val limit=minOf(mtu,247)-3;require(limit>=157 && ticket.size<=limit){"MTU minimal 160"}
        val out=mutableListOf(Packet(ticket,"!O:0"));var offset=0
        for(op in operations){if(op.data==null){val p=ByteBuffer.allocate(14).order(ByteOrder.LITTLE_ENDIAN);p.put(0xa5.toByte()).put(6.toByte()).putInt(offset).putInt(op.src).putInt(op.len);offset+=op.len;out.add(Packet(p.array(),"!O:$offset"))}else{var i=0;while(i<op.len){val n=minOf(limit-6,op.len-i);val p=ByteBuffer.allocate(6+n).order(ByteOrder.LITTLE_ENDIAN);p.put(0xa5.toByte()).put(2.toByte()).putInt(offset).put(op.data,i,n);i+=n;offset+=n;out.add(Packet(p.array(),"!O:$offset"))}}}
        require(offset==targetSize);out.add(Packet(byteArrayOf(0xa5.toByte(),3),"!O:BOOT"));require(out.sumOf{it.bytes.size}<targetSize){"Delta tidak lebih kecil dari full BIN"};return out
    }
    companion object {
        fun parse(bytes:ByteArray,version:String,baseHash:String,baseSize:Int,targetHash:String,targetSize:Int):DeltaPackage{
            require(bytes.size in 8..0x140000 && baseSize in 288..0x140000 && targetSize in 288..0x140000)
            val b=ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);val magic=ByteArray(4);b.get(magic);require(String(magic,Charsets.US_ASCII)=="EDP1")
            val n=b.short.toInt() and 65535;require(n in 87..151 && b.remaining()>n);val t=ByteArray(n);b.get(t)
            val v=version.removePrefix("v").split('.').map{it.toInt()};require(v.size==3&&v.all{it in 0..999});val code=v[0]*1000000+v[1]*1000+v[2]
            val m=ByteBuffer.wrap(t).order(ByteOrder.LITTLE_ENDIAN);fun hex(x:ByteArray)=x.joinToString(""){"%02x".format(it.toInt() and 255)}
            require(t[0]==0xa5.toByte()&&t[1]==5.toByte()&&(t[78].toInt() and 255)==n-79&&m.getInt(2)==code&&m.getInt(6)==targetSize&&m.getInt(42)==baseSize&&hex(t.copyOfRange(10,42))==targetHash&&hex(t.copyOfRange(46,78))==baseHash){"Ticket tidak cocok dengan manifest"}
            val ops=mutableListOf<Op>();var produced=0;var end=false
            while(b.hasRemaining()){when(b.get().toInt() and 255){255->{end=true;break};0->{val src=b.int;val len=b.int;require(src>=0&&len in 1..65536&&src<=baseSize-len&&len<=targetSize-produced);ops.add(Op(src,len,null));produced+=len};1->{val len=b.int;require(len>0&&len<=targetSize-produced&&len<=b.remaining());val data=ByteArray(len);b.get(data);ops.add(Op(0,len,data));produced+=len};else->error("Delta opcode invalid")}}
            require(end&&!b.hasRemaining()&&produced==targetSize&&ops.isNotEmpty());return DeltaPackage(t,ops,targetSize)
        }
    }
}
