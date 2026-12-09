import sys,unittest,asyncio,struct,tempfile,json
from pathlib import Path
sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'tools'))
from transport import transfer,candidate
from release import ticket,public,ec
from prepare import key_arrays
class Fake:
    def __init__(self,q,bad=False):self.q=q;self.bad=bad;self.packets=[]
    async def write_gatt_char(self,rx,p,response):
        self.packets.append(p)
        if p[1]==1:await self.q.put('!O:0')
        elif p[1]==2:await self.q.put('!O:ERR:OFFSET' if self.bad else '!O:'+str(struct.unpack('<I',p[2:6])[0]+len(p)-6))
        elif p[1]==3:await self.q.put('!O:BOOT')
class Tests(unittest.IsolatedAsyncioTestCase):
    async def test_transfer(self):
        q=asyncio.Queue();c=Fake(q);data=b'x'*700;progress=[]
        await transfer(c,q,data,b'\xa5\x01',247,lambda a,b,c:progress.append(a))
        self.assertEqual(progress,[238,476,700]);self.assertEqual(c.packets[-1],b'\xa5\x03');self.assertEqual(b''.join(x[6:] for x in c.packets[1:-1]),data)
    async def test_wrong_ack(self):
        q=asyncio.Queue();c=Fake(q,True)
        with self.assertRaises(RuntimeError):await transfer(c,q,b'x'*300,b'\xa5\x01',247,lambda *a:None)
        self.assertEqual(c.packets[-1],b'\xa5\x04');self.assertNotIn(b'\xa5\x03',c.packets)
    async def test_cancel(self):
        q=asyncio.Queue();c=Fake(q)
        with self.assertRaises(RuntimeError):await transfer(c,q,b'x'*300,b'\xa5\x01',247,lambda *a:None,lambda:True)
        self.assertNotIn(b'\xa5\x03',c.packets)
    async def test_mtu(self):
        q=asyncio.Queue();c=Fake(q)
        with self.assertRaises(RuntimeError):await transfer(c,q,b'x',b'\xa5\x01',23,lambda *a:None)
        self.assertFalse(c.packets)
    def test_candidate(self):
        k=ec.generate_private_key(ec.SECP256R1());b=bytearray(4096);b[0]=0xe9;b[12]=5;b[32:36]=b'\x32\x54\xcd\xab';b=bytes(b)
        with tempfile.TemporaryDirectory() as t:
            p=Path(t);(p/'b').write_bytes(b);(p/'pub').write_bytes(public(k));(p/'t').write_text(json.dumps(ticket(b,'0.9.1',k)));self.assertEqual(candidate(p/'b',p/'t',p/'pub')[0],b)
            (p/'b').write_bytes(b[:-1]+b'x')
            with self.assertRaises(ValueError):candidate(p/'b',p/'t',p/'pub')
if __name__=='__main__':unittest.main()
