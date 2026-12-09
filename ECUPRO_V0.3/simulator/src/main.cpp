#include <Arduino.h>
// Isolated 3.3 V UART bench ONLY. Never connect to 12 V K-line or vehicle.
HardwareSerial bus(1);
uint8_t frames[256][64]={}; uint8_t sizes[256]={};
uint8_t dtcFrames[2][4][12]={}; bool dtcSet[2][4]={};
uint8_t req[8]; size_t n=0; uint32_t last=0;
String line;
bool ignitionOn=false; // only respond after a complete profile is applied
uint8_t sum(const uint8_t*p,size_t l){uint8_t s=0;while(l--)s+=*p++;return s;}
void reply(uint8_t *p,size_t l){delay(5);bus.write(p,l);bus.flush();}
void handle(){
 if(!ignitionOn || sum(req,n)!=0)return;
 if(n==4 && req[0]==0xfe && req[2]==0x72){uint8_t r[]={0x0e,4,0x72,0x7c};reply(r,4);return;}
 if(n!=5 || req[0]!=0x72)return;
 if(req[2]==0 && req[3]==0xf0){uint8_t r[]={2,4,0,0xfa};reply(r,4);return;}
 if(req[2]==0x71){uint8_t t=req[3];if(sizes[t])reply(frames[t],sizes[t]);else{uint8_t r[]={2,5,0x71,t,0};r[4]=-sum(r,4);reply(r,5);}return;}
 if(req[2]==0x73||req[2]==0x74){int s=req[2]-0x73,p=req[3];if(p>=1&&p<=3&&dtcSet[s][p])reply(dtcFrames[s][p],12);}
}
void config(String s){
 s.trim();
 if(s=="OFF" || s=="ON"){
   ignitionOn=false; n=0; while(bus.available())bus.read();
   if(s=="ON" && !sizes[0]){Serial.println("ERR no ECM ID");return;}
   ignitionOn=(s=="ON"); Serial.println(ignitionOn?"OK ON":"OK OFF");return;
 }
 if(s=="CLEAR"){memset(sizes,0,sizeof(sizes));memset(dtcSet,0,sizeof(dtcSet));Serial.println("OK CLEAR");return;}
 if(!s.startsWith("FRAME "))return;
 String h=s.substring(6);uint8_t b[64];int l=h.length()/2;
 if(h.length()%2||l<5||l>64){Serial.println("ERR length");return;}
 for(int i=0;i<l;i++){String pair=h.substring(2*i,2*i+2);char* end;long v=strtol(pair.c_str(),&end,16);if(*end||v<0||v>255){Serial.println("ERR hex");return;}b[i]=v;}
 if(b[0]!=2||b[1]!=l||sum(b,l)){Serial.println("ERR frame");return;}
 if(b[2]==0x71){memcpy(frames[b[3]],b,l);sizes[b[3]]=l;}
 else if((b[2]==0x73||b[2]==0x74)&&l==12&&b[3]>=1&&b[3]<=3){memcpy(dtcFrames[b[2]-0x73][b[3]],b,12);dtcSet[b[2]-0x73][b[3]]=true;}
 else {Serial.println("ERR service");return;}Serial.println("OK FRAME");
}
void setup(){Serial.begin(115200);bus.begin(10400,SERIAL_8N1,16,17);Serial.println("ECUPRO ECU SIM S02 (ignition OFF)");}
void loop(){while(Serial.available()){char c=Serial.read();if(c=='\n'){config(line);line="";}else if(c!='\r'&&line.length()<150)line+=c;}
 while(bus.available()){uint32_t now=millis();if(now-last>20)n=0;last=now;uint8_t b=bus.read();if(!n && b!=0x72&&b!=0xfe)continue;req[n++]=b;if(n==2&&(req[1]<4||req[1]>5)){n=0;continue;}if(n>=2&&n==req[1]){handle();n=0;}if(n>=sizeof(req))n=0;}}
