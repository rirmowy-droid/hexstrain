"""Tworzy harness.html: kopię aplikacji, w której silnik da się renderować offline (OfflineAudioContext)."""
import sys,os
src=os.path.join(os.path.dirname(__file__),'..','index.html');s=open(src,encoding='utf-8').read()
s=s.replace("try{ctx=eco?","try{ctx=window.__mkCtx?window.__mkCtx():eco?")
s=s.replace("renderPresets();refreshAll();","window.__eng={get vload(){return VLOAD},ensure,schedStep,S,loadPreset,loadMode,MODES,applyAll,SD,PRE,DP,BP,SMP,decodeSlot,get ctx(){return ctx}};renderPresets();refreshAll();",1)
open(os.path.join(os.path.dirname(__file__),'harness.html'),'w',encoding='utf-8').write(s);print('harness.html gotowy')
