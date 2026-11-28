from pathlib import Path
import hashlib
import json
import configparser
import os

root = Path(__file__).resolve().parents[1]
game = Path(os.environ.get('XIVRENDER_GAME_DIR', r'F:\GamesSSD\Steam\steamapps\common\FINAL FANTASY XIV Online\game'))
def read(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))
def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest().upper()
installation = read(game/'XIVRender/installation.json')
assert installation['milestone'].startswith('0.4.16:')
for entry in installation['files']:
    assert digest(game/entry['file']) == entry['sha256'], entry['file']
protected = read(root/'build/repair-0416-protected-before.json')
for entry in protected:
    if entry['file'] != 'XIVRender.ini':
        assert digest(game/entry['file']) == entry['sha256'], entry['file']
before = configparser.ConfigParser(interpolation=None)
after = configparser.ConfigParser(interpolation=None)
before.read(root/'build/repair-0416-settings-before.ini', encoding='utf-8-sig')
after.read(game/'XIVRender.ini', encoding='utf-8-sig')
assert after.getboolean('frame_generation', 'fsr_mfg')
after.remove_option('frame_generation', 'fsr_mfg')
before.remove_option('frame_generation', 'fsr_mfg')
assert {s:dict(before[s]) for s in before.sections()} == {s:dict(after[s]) for s in after.sections()}, 'Unexpected settings changes'
xl_root = Path(os.environ.get('XIVLAUNCHER_DIR') or (Path(os.environ['APPDATA']) / 'XIVLauncher'))
assert read(xl_root / 'installedPlugins/FFXIVOptiScalerCompanion/0.1.3.0/FFXIVOptiScalerCompanion.json')['Disabled']
for name in ('enabler', 'enabler-reshade', 'nr-reshade', 'hdr-reshade', 'output-switch-reshade'):
    assert read(root/f'build/{name}-passed.json')['passed'], name
result = {
    'version':'0.4.16', 'deployed':True, 'addon_sha256':digest(game/'XIVRender.addon64'),
    'verified_installed_files':len(installation['files']),
    'protected_files_unchanged':sum(p['file'] != 'XIVRender.ini' for p in protected),
    'settings_change':'Only frame_generation.fsr_mfg=true',
    'companion_disabled':True, 'backup_directory':installation['backup_directory'],
    'validation':'21 suites; distinct 3X/4X pixels; live PQ provider/resize/source retirement; two-pass NR; installed ReShade/REST lifecycle and normal shutdown; HDR/output checks',
    'gameplay':'pending', 'presr_rest_hud':'Audited; not implemented in this build'
}
(root/'build/repair-0416-deployment.json').write_text(json.dumps(result,indent=2)+'\n', encoding='utf-8')
print(json.dumps(result,indent=2))
