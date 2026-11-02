"""Build a local complete install ZIP from an explicit production inventory.

The all-runtime package is not automatically uploaded: bundled proprietary
models/adapters retain separate terms. No personal logs/presets/game DLLs.
"""
from pathlib import Path
import argparse, hashlib, json, re, shutil, subprocess, tempfile, zipfile

def digest(path):
    with open(path, 'rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest().upper()

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument('--source-repo',type=Path,required=True)
    ap.add_argument('--source-ref',required=True)
    ap.add_argument('--game-directory',type=Path,required=True,help='Supplies only the verified ReShade and REST binaries')
    ap.add_argument('--rest-license',type=Path,required=True)
    ap.add_argument('--reshade-license',type=Path,required=True)
    ap.add_argument('--validation-log',type=Path,required=True)
    ap.add_argument('--output',type=Path,required=True)
    args=ap.parse_args()
    root=Path(__file__).resolve().parent.parent
    version=re.search(r'project\(XIVRender VERSION ([0-9.]+)',(root/'CMakeLists.txt').read_text()).group(1)
    if '100% tests passed out of 26' not in args.validation_log.read_text():
        raise SystemExit('The complete automated suite must pass before packaging.')
    stamp=root/'build/tests-passed.stamp'
    if not stamp.is_file() or (root/'build/XIVRender.addon64').stat().st_mtime_ns>stamp.stat().st_mtime_ns:
        raise SystemExit('The addon changed after the passing test suite.')
    commit=subprocess.check_output(['git','rev-parse',args.source_ref],cwd=args.source_repo,text=True).strip()
    if subprocess.check_output(['git','status','--porcelain'],cwd=args.source_repo,text=True).strip():
        raise SystemExit('Commit the source package first; source correspondence must be explicit.')
    # Ensure the package's project sources correspond to the selected commit.
    for folder in ('src','include','tools','shaders','packaging'):
        for path in (root/folder).rglob('*'):
            if not path.is_file() or path.suffix in ('.pyc','.exe','.dll','.pdb') or '__pycache__' in path.parts: continue
            relative=path.relative_to(root)
            other=args.source_repo/relative
            if not other.is_file() or path.read_bytes()!=other.read_bytes():
                raise SystemExit(f'Source checkout differs: {relative}')
    args.output.parent.mkdir(parents=True,exist_ok=True)
    if args.output.exists(): raise SystemExit('Refusing to overwrite an existing release ZIP.')
    with tempfile.TemporaryDirectory(prefix='xivrender-package-',dir=root/'build') as temporary:
        stage=Path(temporary); rows=[]
        assert stage.resolve().parent==(root/'build').resolve(), 'Temporary cleanup must remain inside the build directory'
        def payload(source,target,mode='replace'):
            source=Path(source)
            if not source.is_file(): raise SystemExit(f'Missing package input: {source}')
            relative=Path('payload')/target
            dest=stage/relative; dest.parent.mkdir(parents=True,exist_ok=True); shutil.copy2(source,dest)
            rows.append({'source':relative.as_posix(),'target':Path(target).as_posix(),'mode':mode,'sha256':digest(dest),'bytes':dest.stat().st_size})
        payload(root/'build/XIVRender.addon64','XIVRender.addon64')
        payload(root/'build/00_XIVRenderPhase.addon64','00_XIVRenderPhase.addon64')
        payload(root/'shaders/XIVRender_Guides.fx','reshade-shaders/Shaders/XIVRender_Guides.fx','guides')
        for path in sorted((root/'runtime').rglob('*')):
            if not path.is_file() or path.suffix.lower() not in ('.dll','.ini','.json','.txt','.md'): continue
            if path.name=='XIVRender_nvngx.dll_nr.dll': continue
            payload(path,Path('XIVRender/runtime')/path.relative_to(root/'runtime'))
        payload(root/'build/runtime/XIVRender_nvngx.dll_nr.dll','XIVRender/runtime/XIVRender_nvngx.dll_nr.dll')
        default=stage/'defaults.ini'
        subprocess.run([str(root/'build/configure_settings.exe'),str(default)],check=True,capture_output=True)
        payload(default,'XIVRender.ini','preserve');default.unlink()
        for name in ('LICENSE','THIRD_PARTY_NOTICES.md'):
            payload(root/name,'XIVRender/'+name)
        for path in sorted((root/'docs').glob('*.md')): payload(path,'XIVRender/docs/'+path.name)
        payload(root/'tools/analyze_fg_recording.py','XIVRender/tools/analyze_fg_recording.py')
        for path in (root/'include/xivrender/renodx').glob('*'):
            if path.name in ('LICENSE','NOTICE.md'): payload(path,'XIVRender/renodx/'+path.name)
        payload(args.game_directory/'dxgi.dll','dxgi.dll','preserve')
        payload(args.game_directory/'ReshadeEffectShaderToggler.addon64','ReshadeEffectShaderToggler.addon64','preserve')
        payload(root/'packaging/ReShade.ini','ReShade.ini','preserve')
        payload(root/'packaging/ReshadeEffectShaderToggler.ini','ReshadeEffectShaderToggler.ini','preserve')
        for source,name in [(args.rest_license,'REST-LICENSE.txt'),(args.reshade_license,'ReShade-LICENSE.txt'),
                            (root/'external/imgui/LICENSE.txt','ImGui-LICENSE.txt'),(root/'external/minhook/LICENSE.txt','MinHook-LICENSE.txt')]:
            payload(source,'XIVRender/licenses/'+name)
        for name in ('Install.cmd','INSTALL.md','DISTRIBUTION.md'):
            shutil.copy2(root/'packaging'/name,stage/name)
        shutil.copy2(root/'tools/install-package.ps1',stage/'Install-XIVRender.ps1')
        shutil.copy2(root/'tools/install-transaction.ps1',stage/'install-transaction.ps1')
        source_zip=stage/f'XIVRender-{version}-source.zip'
        subprocess.run(['git','archive','--format=zip','--output',str(source_zip),commit],cwd=args.source_repo,check=True)
        manifest={'schema':1,'version':version,'source_commit':commit,
                  'source_url':f'https://github.com/SirenBrink/FFXIVRender/tree/{commit}',
                  'distribution':'Local complete runtime bundle; proprietary component redistribution terms unresolved. See DISTRIBUTION.md.',
                  'validation':'26 automated suites and native DLSS startup passed; full final-build hardware/gameplay acceptance pending.',
                  'files':rows}
        (stage/'package-manifest.json').write_text(json.dumps(manifest,indent=2)+'\n',encoding='utf-8')
        entries=sorted(p for p in stage.rglob('*') if p.is_file())
        (stage/'SHA256SUMS.txt').write_text(''.join(digest(p)+'  '+p.relative_to(stage).as_posix()+'\n' for p in entries),encoding='utf-8')
        subprocess.run(['powershell.exe','-NoProfile','-ExecutionPolicy','Bypass','-File',str(stage/'Install-XIVRender.ps1'),'-VerifyOnly'],check=True)
        with zipfile.ZipFile(args.output,'x',compression=zipfile.ZIP_DEFLATED,compresslevel=5) as archive:
            for path in sorted(stage.rglob('*')):
                if path.is_file(): archive.write(path,path.relative_to(stage).as_posix())
    # Read back every member and verify the complete archive, including source.
    with zipfile.ZipFile(args.output) as archive:
        if archive.testzip() is not None: raise SystemExit('ZIP CRC validation failed.')
        for line in archive.read('SHA256SUMS.txt').decode().splitlines():
            expected,name=line.split('  ',1)
            if hashlib.sha256(archive.read(name)).hexdigest().upper()!=expected: raise SystemExit(f'ZIP hash mismatch: {name}')
    checksum=digest(args.output)
    args.output.with_suffix('.zip.sha256').write_text(checksum+'  '+args.output.name+'\n',encoding='utf-8')
    print(json.dumps({'zip':str(args.output),'bytes':args.output.stat().st_size,'sha256':checksum,'source_commit':commit,'payload_files':len(rows),'verified':True}))

if __name__=='__main__': main()
