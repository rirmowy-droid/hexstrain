import asyncio,json,sys
from playwright.async_api import async_playwright
JS="""async ({mode,vi})=>{const E=window.__eng;E.loadMode(mode,vi);const sr=44100,bars=8,dur=bars*16*(60/E.S.bpm/4)+2;
 window.__mkCtx=()=>{const c=new OfflineAudioContext(2,Math.ceil(sr*dur),sr);c.resume=()=>Promise.resolve();return c};
 await E.ensure();E.applyAll();await new Promise(r=>setTimeout(r,50));const sd=E.SD();for(let n=0;n<bars*16;n++)E.schedStep(n,.05+n*sd);
 const t0=performance.now();await E.ctx.startRendering();return {ms:performance.now()-t0,dur}}"""
async def main(path):
    async with async_playwright() as p:
        b=await p.chromium.launch(executable_path='/usr/bin/google-chrome',args=['--disable-features=AudioServiceOutOfProcess'])
        tot=0
        for m,vi in [('crim',0),('crim',2),('cc',0),('cc',1),('gaga',0),('gaga',1)]:
            pg=await b.new_page();await pg.goto('file://'+path)
            r=await pg.evaluate(JS,{'mode':m,'vi':vi});load=r['ms']/1000/r['dur']*100;tot+=load
            print(f"{m}{vi}: obciążenie {load:5.1f}% czasu rzeczywistego");await pg.close()
        print('średnio',round(tot/6,1));await b.close()
asyncio.run(main(sys.argv[1]))
