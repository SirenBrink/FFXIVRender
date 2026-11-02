"""Check HDR moving highlights behind opaque and transparent native UI."""
import argparse,json,struct,math
from pathlib import Path
def decode(v):
    p=(v/1023)**(32/2523)
    return (max(p-3424/4096,0)/max(2413/128-(2392/128)*p,1e-6))**(16384/2610)
def encode(v):
    p=max(v,0)**(2610/16384)
    return ((3424/4096+(2413/128)*p)/(1+(2392/128)*p))**(2523/32)*1023
def validate(directory):
    evidence=[]
    for frame,factor in ((25,3),(45,5),(85,6)):
        images=[struct.unpack('<'+str(1280*720)+'I',(directory/f'{frame}-{i}-1280x720-24.raw').read_bytes()) for i in range(factor)]
        real=images[-1];opaque=0;error=0
        for image in images[:-1]:
            for x in range(510,990):
                opaque+=image[360*1280+x]!=real[360*1280+x]
                for channel in (0,10,20):
                    get=lambda a,y:(a[y*1280+x]>>channel)&1023
                    expected=encode(decode(get(real,240))+(128/255)*(decode(get(image,500))-decode(get(real,500))))
                    error=max(error,abs(get(image,240)-expected))
        evidence.append(dict(factor=factor,opaque_changed_pixels=opaque,transparent_max_code_error=error))
    passed=all(e['opaque_changed_pixels']==0 and e['transparent_max_code_error']<=2.1 for e in evidence)
    return dict(passed=passed,scope='Native UI replay and production HDR composition; not gameplay capture',factors=evidence)
if __name__=='__main__':
    p=argparse.ArgumentParser();p.add_argument('directory',type=Path);args=p.parse_args()
    result=validate(args.directory);print(json.dumps(result,indent=2));raise SystemExit(0 if result['passed'] else 1)
