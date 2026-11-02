"""Require moving intermediate images after game post, ReShade, HDR and UI composition."""
import argparse,json,struct
from pathlib import Path

def validate(directory,fmt,extended=False):
    evidence=[]
    for frame,factor in ((25,3),(45,5 if extended else 4),(85,6 if extended else 4)):
        positions=[];images=[];masses=[];partial_edges=[]
        for i in range(factor):
            data=(directory/f'{frame}-{i}-1280x720-{fmt}.raw').read_bytes()
            assert len(data)==1280*720*4,'Incomplete content readback'
            pixels=struct.unpack('<'+str(1280*720)+'I',data)
            red=[(v&1023) if fmt==24 else (v&255) for v in pixels[360*1280:361*1280]]
            weights=[max(v-red[0],0) for v in red];mass=sum(weights)
            assert mass>100,'Missing moving contrast'
            partial=sum(red[0]+2<v<max(red)-2 for v in red)
            assert partial<=4,f'Composed intermediate is a crossfade/blur: {partial} partial edge pixels'
            masses.append(mass);partial_edges.append(partial)
            positions.append(sum(x*v for x,v in enumerate(weights))/mass)
            images.append(pixels)
        for i,pos in enumerate(positions):
            expected=positions[-1]-12*(factor-1-i)/factor
            # 12/5 has fractional phases; sharp nearest-pixel edges quantize by up to .5px.
            assert abs(pos-expected)<(.51 if factor==5 else .15),f'{factor}X lost interpolated motion after composition: {positions}'
            assert abs(masses[i]/masses[-1]-1)<.02,'Composed moving object lost contrast/area'
        # Stationary UI must remain the current real image, not be warped.
        for pixels in images[:-1]:
            assert all(pixels[y*1280+x]==images[-1][y*1280+x] for y in (10,40,65) for x in (10,60,100)),'Stationary UI changed during interpolation'
        evidence.append(dict(frame=frame,factor=factor,centroids=positions,partial_edge_pixels=partial_edges,stationary_ui_preserved=True))
    return dict(passed=True,format=fmt,scope='Production REST/HDR composition with game post and ReShade; not gameplay capture',images=evidence)

if __name__=='__main__':
    p=argparse.ArgumentParser();p.add_argument('directory',type=Path);p.add_argument('--format',type=int,choices=(24,28),required=True);p.add_argument('--extended',action='store_true');args=p.parse_args()
    print(json.dumps(validate(args.directory,args.format,args.extended),indent=2))
