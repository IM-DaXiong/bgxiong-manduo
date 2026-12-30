"""Check three fixed real camera frames for clipped whites and restored contrast."""
from pathlib import Path
import sys,json,shutil
import numpy as np
from PIL import Image

from test_style_delivery import Agent
exe,out,src=[Path(v).resolve() for v in sys.argv[1:4]]
agent=Agent(exe,out,src)
try:
    for f in ['20230618_S39408.MP4','20230618_S39478.MP4','PS1_2386.MOV']:
        for lut in ['none','vlog_to_709' if f.startswith('PS1') else 'slog3_to_709']:
            x=agent('read_source_frames',view='board',paths=[str(src/f)],samplesPerClip=1,maxTiles=1,previewLut=lut,maxDimension=480,labelTiles=False,format='png')
            file=out/(f+'-'+lut+'.png')
            shutil.copyfile(x['outputPath'],file)
            ar=np.asarray(Image.open(file).convert('L'))
            if lut=='none':
                frame=x['tiles'][0]['frame']
                before=np.percentile(ar,[5,95])
            else:
                assert frame==x['tiles'][0]['frame']
                assert np.mean((ar==0)|(ar==255))<0.001, f
                assert np.ptp(np.percentile(ar,[5,95]))>np.ptp(before), f
            print(f,lut,x['tiles'][0]['frame'],np.percentile(ar,[1,5,95,99]),'extreme',round(float(np.mean((ar==0)|(ar==255))),5))
finally:agent.close()
