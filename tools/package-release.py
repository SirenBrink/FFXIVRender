"""Build a local manual-install ZIP from an explicit production inventory.

The all-runtime package is not automatically uploaded: bundled proprietary
models/adapters retain separate terms. Includes the game-facing DLSS runtime;
no personal logs, presets or game executable.
"""
from pathlib import Path
import argparse, hashlib, json, re, shutil, subprocess, tempfile, zipfile

PRODUCTION_RUNTIMES = (
    'd3d12/D3D12Core.dll', 'd3d12/LICENSE.txt', 'd3d12/redistribution-notice.txt',
    'sl.interposer.dll', 'sl.common.dll', 'sl.dlss.dll', 'sl.dlss_g.dll', 'sl.reflex.dll', 'sl.pcl.dll',
    'nvngx_dlss.dll', 'nvngx_dlssg.dll', 'streamline.license.txt', 'nvngx_dlss.license.txt', 'reflex.license.txt',
    'nr/310.9.16-compat/nvngx_dlssnr.dll', 'nr/310.8-compat/nvngx_dlssnr.dll',
    'fg/libxess_fg.dll', 'fg/libxell.dll', 'fg/amd_fidelityfx_framegeneration_dx12.dll',
    'fg/dlss-enabler-headless.dll', 'fg/enabler-manifest.json',
    'fg/xess.LICENSE.txt', 'fg/fsr.LICENSE.md', 'fg/fsr.THIRD_PARTY_NOTICES.md', 'fg/antilag2.LICENSE.txt', 'fg/manifest.json',
    'fg/dlssg_sm86/dlssg_sm86.dll', 'fg/dlssg_sm86/dlssg_sm86.ini', 'fg/dlssg_sm86/ReShade.ini',
    'fg/dlssg_sm86/README.txt', 'fg/dlssg_sm86/SHA256SUMS.txt', 'fg/dlssg_sm86/manifest.json',
)

def digest(path):
    with open(path, 'rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest().upper()

def read_log_text(path: Path) -> str:
    raw = path.read_bytes()
    if raw.startswith(b'\xff\xfe') or raw.startswith(b'\xfe\xff'):
        return raw.decode('utf-16', errors='replace')
    return raw.decode('utf-8-sig', errors='replace')

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument('--source-repo',type=Path,required=True)
    ap.add_argument('--source-ref',required=True)
    ap.add_argument('--game-directory',type=Path,required=True,help='Supplies only the REST binary')
    ap.add_argument('--rest-license',type=Path,required=True)
    ap.add_argument('--validation-log',type=Path,required=True)
    ap.add_argument('--output',type=Path,required=True)
    args=ap.parse_args()
    if args.output.suffix.lower() != '.zip':
        raise SystemExit('Output path must end in .zip.')
    root=Path(__file__).resolve().parent.parent
    version=re.search(r'project\(XIVRender VERSION ([0-9.]+)',(root/'CMakeLists.txt').read_text(encoding='utf-8')).group(1)
    passed_match=re.search(r'100% tests passed(?:, 0 tests failed)? out of (\d+)', read_log_text(args.validation_log))
    if not passed_match or int(passed_match.group(1)) < 31:
        raise SystemExit('The complete automated suite must pass before packaging.')
    suite_count=int(passed_match.group(1))
    stamp=root/'build/tests-passed.stamp'
    if not stamp.is_file():
        raise SystemExit('Missing passing test suite stamp.')
    for built in ('build/XIVRender.addon64', 'build/00_XIVRenderPhase.addon64', 'build/runtime/XIVRender_nvngx.dll_nr.dll'):
        if not (root/built).is_file() or (root/built).stat().st_mtime_ns > stamp.stat().st_mtime_ns:
            raise SystemExit(f'Built artifact changed after the passing test suite: {built}')
    commit=subprocess.check_output(['git','rev-parse',args.source_ref],cwd=args.source_repo,text=True).strip()
    head=subprocess.check_output(['git','rev-parse','HEAD'],cwd=args.source_repo,text=True).strip()
    if commit!=head or subprocess.check_output(['git','status','--porcelain'],cwd=args.source_repo,text=True).strip():
        raise SystemExit('Commit the source package first; source correspondence must be explicit.')
    # Ensure the package's project sources correspond to the selected commit.
    for top in ('CMakeLists.txt', 'LICENSE', 'THIRD_PARTY_NOTICES.md'):
        if not (args.source_repo/top).is_file() or (root/top).read_bytes() != (args.source_repo/top).read_bytes():
            raise SystemExit(f'Source checkout differs: {top}')
    for folder in ('src','include','tools','shaders','packaging','tests'):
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
        def payload(source,target):
            source=Path(source)
            if not source.is_file(): raise SystemExit(f'Missing package input: {source}')
            relative=Path(target)
            dest=stage/relative; dest.parent.mkdir(parents=True,exist_ok=True); shutil.copy2(source,dest)
            rows.append({'path':relative.as_posix(),'sha256':digest(dest),'bytes':dest.stat().st_size})
        if digest(root/'runtime/d3d12/D3D12Core.dll').lower() != '37fa14281a58cc834076971873006feb8a8d25cddc908d1a345bda1b149ffc7d':
            raise SystemExit('Direct3D compatibility runtime differs from the pinned Microsoft package.')
        if digest(root/'runtime/fg/dlssg_sm86/dlssg_sm86.dll').upper() != '7489A89BF593CDA243D95C62E6D8B75905D9774E27B7B2D53B91625A79C05CA4':
            raise SystemExit('SM75/SM86 runtime differs from the pinned compatibility package.')
        if digest(root/'runtime/fg/dlss-enabler-headless.dll').upper() != '1A2807D50C13BC4FABC19EED3B50680E2FF49BCF2B35D3505B359E944BC7DFA4':
            raise SystemExit('Private DLSS Enabler adaptation differs from its validated hash.')
        payload(root/'build/XIVRender.addon64','XIVRender.addon64')
        payload(root/'build/00_XIVRenderPhase.addon64','00_XIVRenderPhase.addon64')
        payload(root/'fonts/Inter-Regular.ttf','XIVRender/fonts/Inter-Regular.ttf')
        payload(root/'fonts/Inter-LICENSE.txt','XIVRender/fonts/Inter-LICENSE.txt')
        payload(root/'tools/penumbra_tex_optimizer.py','XIVRender/tools/penumbra_tex_optimizer.py')
        payload(root/'tools/Optimize-Penumbra-Textures.cmd','XIVRender/tools/Optimize-Penumbra-Textures.cmd')
        payload(root/'external/nvapi/License.txt','XIVRender/licenses/NVAPI-LICENSE.txt')
        # FFXIV loads SR from beside ffxiv_dx11.exe. The private runtime copy
        # cannot satisfy that startup dependency if the root DLL was removed.
        payload(root/'runtime/nvngx_dlss.dll','nvngx_dlss.dll')
        payload(root/'shaders/XIVRender_Hudless.fx','reshade-shaders/Shaders/XIVRender_Hudless.fx')
        # Optional provider; only the free ReShade.fxh header is required.
        payload(root/'shaders/XIVRender_Guides.fx','XIVRender/optional-shaders/XIVRender_Guides.fx')
        payload(root/'shaders/XIVRender_Guides.fxh','XIVRender/optional-shaders/XIVRender_Guides.fxh')
        for relative_runtime in PRODUCTION_RUNTIMES:
            payload(root/'runtime'/relative_runtime, Path('XIVRender/runtime')/relative_runtime)
        payload(root/'build/runtime/XIVRender_nvngx.dll_nr.dll','XIVRender/runtime/XIVRender_nvngx.dll_nr.dll')
        # Built-in defaults handle fresh installs; omit XIVRender.ini so manual
        # upgrades cannot overwrite the user's preferences.
        for name in ('LICENSE','THIRD_PARTY_NOTICES.md'):
            payload(root/name,'XIVRender/'+name)
        for path in sorted((root/'include/xivrender/renodx').glob('*')):
            if path.name in ('LICENSE','NOTICE.md'): payload(path,'XIVRender/renodx/'+path.name)
        payload(args.game_directory/'ReshadeEffectShaderToggler.addon64','ReshadeEffectShaderToggler.addon64')
        payload(root/'packaging/ReshadeEffectShaderToggler.ini','ReshadeEffectShaderToggler.ini')
        for source,name in [(args.rest_license,'REST-LICENSE.txt'),(root/'external/reshade/LICENSE.md','ReShade-API-LICENSE.md'),
                            (root/'external/imgui/LICENSE.txt','ImGui-LICENSE.txt'),(root/'external/minhook/LICENSE.txt','MinHook-LICENSE.txt')]:
            payload(source,'XIVRender/licenses/'+name)
        readme=(root/'packaging/INSTALL.md').read_text(encoding='utf-8')
        readme+=('\n## Corresponding source\n\n'
                 f'Source revision: `{commit}`. '
                 f'[Browse source](https://github.com/SirenBrink/FFXIVRender/tree/{commit}) or '
                 f'[download corresponding source](https://github.com/SirenBrink/FFXIVRender/archive/{commit}.zip).\n')
        (stage/'README.md').write_text(readme,encoding='utf-8')
        rows.append({'path':'README.md','sha256':digest(stage/'README.md'),'bytes':(stage/'README.md').stat().st_size})
        manifest={'schema':1,'version':version,'source_commit':commit,
                  'source_url':f'https://github.com/SirenBrink/FFXIVRender/tree/{commit}',
                  'distribution':'Local runtime bundle; proprietary component redistribution terms unresolved. See GitHub packaging/DISTRIBUTION.md.',
                  'validation':f'{suite_count} automated suites and native DLSS startup passed; full final-build hardware/gameplay acceptance pending.',
                  'files':rows}
        with zipfile.ZipFile(args.output,'x',compression=zipfile.ZIP_DEFLATED,compresslevel=5) as archive:
            for path in sorted(stage.rglob('*')):
                if path.is_file(): archive.write(path,path.relative_to(stage).as_posix())
    # Read back every member. Verification metadata stays beside the ZIP rather
    # than cluttering the user's installation tree.
    with zipfile.ZipFile(args.output) as archive:
        if archive.testzip() is not None: raise SystemExit('ZIP CRC validation failed.')
        if archive.read('nvngx_dlss.dll')!=archive.read('XIVRender/runtime/nvngx_dlss.dll'):
            raise SystemExit('Game-facing and private DLSS runtime copies differ.')
        if sorted(archive.namelist())!=sorted(row['path'] for row in rows): raise SystemExit('ZIP inventory mismatch.')
        for row in rows:
            expected,name=row['sha256'],row['path']
            if hashlib.sha256(archive.read(name)).hexdigest().upper()!=expected: raise SystemExit(f'ZIP hash mismatch: {name}')
    checksum=digest(args.output)
    manifest['sha256']=checksum
    Path(f'{args.output}.manifest.json').write_text(json.dumps(manifest,indent=2)+'\n',encoding='utf-8')
    Path(f'{args.output}.sha256').write_text(checksum+'  '+args.output.name+'\n',encoding='utf-8')
    print(json.dumps({'zip':str(args.output),'bytes':args.output.stat().st_size,'sha256':checksum,'source_commit':commit,'payload_files':len(rows),'verified':True}))

if __name__=='__main__': main()
