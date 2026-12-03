import asyncio, json, base64, sys, numpy as np
from playwright.async_api import async_playwright
SR=44100
JS="""async ({preset,bars,mute,over,smp,mode,vi})=>{
 if(smp){const wav=(fn,dur)=>()=>{const sr=44100,n=Math.floor(sr*dur),b=new ArrayBuffer(44+n*2),v=new DataView(b);const w=(o,s)=>{for(let i=0;i<s.length;i++)v.setUint8(o+i,s.charCodeAt(i))};w(0,'RIFF');v.setUint32(4,36+n*2,true);w(8,'WAVE');w(12,'fmt ');v.setUint32(16,16,true);v.setUint16(20,1,true);v.setUint16(22,1,true);v.setUint32(24,sr,true);v.setUint32(28,sr*2,true);v.setUint16(32,2,true);v.setUint16(34,16,true);w(36,'data');v.setUint32(40,n*2,true);for(let i=0;i<n;i++)v.setInt16(44+i*2,Math.max(-1,Math.min(1,fn(i/sr)))*32000,true);return b};
  window.__smp={b:wav(t=>Math.tanh(2*Math.sin(2*Math.PI*49*t))*Math.exp(-t*1.2),2),k:wav(t=>Math.sin(2*Math.PI*(60+200*Math.exp(-t*40))*t)*Math.exp(-t*6),.6)}}
 const E=window.__eng; const sr=%d;
 if(mode)E.loadMode(mode,vi);else E.loadPreset(preset); if(over){for(const k in over){Object.assign(E.S[k],over[k])}}
 E.S.mute={k:0,s:0,c:0,h:0,b:0,...mute};
 const dur=bars*16*(60/E.S.bpm/4)+2.5;
 window.__mkCtx=()=>{const c=new OfflineAudioContext(2,Math.ceil(sr*dur),sr);c.resume=()=>Promise.resolve();return c};
 if(window.__smp){for(const k in window.__smp){E.SMP[k]={name:'t',raw:window.__smp[k](),auto:k==='b'}}}
 await E.ensure(); E.applyAll(); for(const k in E.SMP){await E.decodeSlot(k)}
 const ctx=E.ctx; ctx.resume=()=>Promise.resolve();
 // wait for IR timers
 await new Promise(r=>setTimeout(r,50));
 const sd=E.SD(); for(let n=0;n<bars*16;n++) E.schedStep(n,0.05+n*sd);
 const buf=await ctx.startRendering();
 const enc=a=>{const b=new Uint8Array(a.buffer);let s='';for(let i=0;i<b.length;i+=0x8000)s+=String.fromCharCode.apply(null,b.subarray(i,i+0x8000));return btoa(s)};
 return {L:enc(buf.getChannelData(0)),R:enc(buf.getChannelData(1)),bpm:E.S.bpm};
}"""%SR
async def main(jobs,out):
    async with async_playwright() as p:
        b=await p.chromium.launch(executable_path='/usr/bin/google-chrome',args=['--autoplay-policy=no-user-gesture-required'])
        res={}
        for name,job in jobs.items():
            pg=await b.new_page()
            await pg.goto('file://"+__import__("os").path.abspath("harness.html")+"')
            r=await pg.evaluate(JS,job)
            L=np.frombuffer(base64.b64decode(r['L']),dtype=np.float32);R=np.frombuffer(base64.b64decode(r['R']),dtype=np.float32)
            res[name]=np.stack([L,R]); print(name,len(L)/SR,'s peak',float(np.abs(res[name]).max()),flush=True)
            await pg.close()
        await b.close()
    np.savez_compressed(out,**res)
if __name__=='__main__':
    jobs=json.load(open(sys.argv[1])); asyncio.run(main(jobs,sys.argv[2]))
