import json
import os
from pathlib import Path
import shutil
import datetime

project_root = Path(__file__).resolve().parent.parent
root = Path(os.environ.get('XIVLAUNCHER_DIR') or (Path(os.environ['APPDATA']) / 'XIVLauncher'))
config = root / 'dalamudConfig.json'
manifest = root / 'installedPlugins/FFXIVOptiScalerCompanion/0.1.3.0/FFXIVOptiScalerCompanion.json'
backup = project_root / 'deployments' / ('disable-companion-' + datetime.datetime.now().strftime('%Y%m%d-%H%M%S'))
backup.mkdir(parents=True, exist_ok=True)
changes = []
for path in (config, manifest):
    original = path.read_bytes()
    data = json.loads(original.decode('utf-8-sig'))
    if path == manifest:
        assert data['InternalName'] == 'FFXIVOptiScalerCompanion'
        data['Disabled'] = True
        changes.append('Installed Companion disabled')
    else:
        profiles = [data['DefaultProfile']] + data.get('SavedProfiles', {}).get('$values', [])
        for profile in profiles:
            for plugin in profile.get('Plugins', {}).get('$values', []):
                if plugin.get('InternalName') == 'FFXIVOptiScalerCompanion':
                    plugin['IsEnabled'] = False
                    changes.append('Companion disabled in profile')
        for name, settings in data.get('DevPluginSettings', {}).items():
            if isinstance(settings, dict) and name.endswith('FFXIVOptiScalerCompanion.dll'):
                settings['StartOnBoot'] = False
                changes.append('Companion development startup disabled')
        for location in data.get('DevPluginLoadLocations', {}).get('$values', []):
            if location.get('Path', '').endswith('FFXIVOptiScalerCompanion.dll'):
                location['IsEnabled'] = False
                changes.append('Companion development location disabled')
    shutil.copy2(path, backup / path.name)
    assert path.read_bytes() == original, 'Configuration changed during edit'
    path.write_text(json.dumps(data, indent=2, ensure_ascii=False) + '\n', encoding='utf-8')
    assert json.loads(path.read_text(encoding='utf-8')) == data
print('\n'.join(changes))
print('Backup:', backup)
