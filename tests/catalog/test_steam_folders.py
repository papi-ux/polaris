"""Exercise player-approved Steam folders using the product catalog with a fresh process per request."""
import base64
import hashlib
import json
import subprocess
import sys
import tempfile
from pathlib import Path

fixture, old_reference, new_reference = map(Path, sys.argv[1:4])
check_targets = '--with-targets' in sys.argv[4:]
old_pin = 'ace4a0e87a66533a1e00d398cdf13bed2829499fad339d1c8731131b4ccc2bf3'
new_pin = 'bbd88d52e5a5b93b4fdd91a5ca84aa4e674d8e57f9932426391b68d651d65882'
steam_pin = '13556c1a017d16515fd2544068f12891350eccbcccb27b31ea115b1879b48260'
sha = lambda b: hashlib.sha256(b).hexdigest()

def validate(reference, pin):
    config = json.loads(reference.read_bytes())
    mirror = Path(config['mirror'])
    index = (mirror/'index.json').read_bytes()
    assert config['index_sha256'] == sha(index) == pin
    offers = json.loads(index)['packages']
    for offer in offers:
        raw = (mirror/'packages'/(offer['sha256']+'.json')).read_bytes()
        assert len(raw) == offer['bytes'] and sha(raw) == offer['sha256']
    return {v['id']:v for v in offers}

def manifest(directory, number):
    directory.mkdir(parents=True, exist_ok=True)
    (directory/f'appmanifest_{number}.acf').write_text(
        f'"AppState" {{ "appid" "{number}" "name" "Fixture {number}" "StateFlags" "4" }}')

def exercise(root):
    old, new = validate(old_reference,old_pin), validate(new_reference,new_pin)
    assert {k:v for k,v in old.items() if k!='steam'} == {k:v for k,v in new.items() if k!='steam'}
    assert new['steam']['sha256'] == steam_pin
    home = root/'launcher-home'
    native = home/'.local/share/Steam'
    first, second = (root/'volumes'/n for n in ('Alpha','Bravo'))
    registry = native/'steamapps/libraryfolders.vdf'
    statepath = root/'apps.json.catalog-v1.json'
    reference = root/'apps.json.repository-v1.json'
    apps = root/'apps.json'
    configured = root/'manual.png'
    games = [{'uuid':'ba49c510-c7f6-461b-b422-a2747c5d0001','source':'manual','name':'Same','cmd':'fixture-manual','image-path':str(configured)},
             {'uuid':'ba49c510-c7f6-461b-b422-a2747c5d0002','source':'steam','steam-appid':'10101','name':'Same','detached':['synthetic-target']},
             {'uuid':'ba49c510-c7f6-461b-b422-a2747c5d0003','source':'manual','name':'Control','cmd':'synthetic-control'}]
    apps.write_text(json.dumps({'apps':games},indent=2))
    saved = apps.read_bytes()
    protected = {}
    targets = None
    counts = {'requests':0,'scans':0,'target_comparisons':0}
    for path,n in [(native,10101),(first,20202),(second,30303),(home/'.var/app/com.valvesoftware.Steam/data/Steam',40404)]:
        manifest(path/'steamapps',n)
    def register(items):
        text = ['"libraryfolders" {',f'"0" {{ "path" "{native}" }}']
        for slot,path,ident in items:
            text += [f'"{slot}" {{ "path" "{path}" "label" "" "contentid" "{ident}" "apps" {{ "123" "2000" }} }}']
        registry.write_text('\n'.join(text+['}']))
    regs=[(1,first,100),(2,second,200)]
    register(regs)
    def call(action, success=True, **kwargs):
        counts['requests']+=1
        process=subprocess.run([fixture,root],input=json.dumps({'action':action,**kwargs}),text=True,capture_output=True,check=True,timeout=15)
        result=json.loads(process.stdout)
        assert result['status'] is success,(action,result.get('error'))
        assert apps.read_bytes()==saved and json.loads(saved)['apps']==games
        assert all(path.read_bytes()==original for path,original in protected.items())
        return result
    def change(action, **kwargs):
        return call(action,id='steam',revision=call('list')['revision'],**kwargs)
    def batch_sources():
        result=call('library-sources')
        assert not result['fixture_launcher_access']
        return {source['id']:source['batch'] for source in result['connected']}
    def scan(expected, checked_metadata=()):
        counts['scans']+=1
        actual=call('scan')
        assert {int(row['appid']) for row in actual['steam_games']}==set(expected),('discovery',expected,len(actual['steam_games']))
        for path in actual['fixture_launcher_access']:
            assert '.var/app' not in path and '/common/' not in path
            if path in checked_metadata:
                continue  # Checking a once-approved directory must not open any file below it.
            if 'volumes/Alpha/steamapps' in path: assert 20202 in expected
            if 'volumes/Bravo/steamapps' in path: assert 30303 in expected
        if targets is not None:
            assert call('targets')['targets'] == targets
            counts['target_comparisons']+=1
        return actual
    def management():
        result=call('steam-folders',id='steam')
        assert all('appmanifest_' not in x for x in result['fixture_launcher_access'])
        return result
    def pick(result,slot):
        return next(row for row in result['folders'] if row['label'].endswith(f'(Steam folder {slot})'))
    def choice(action,row,result,ok=True):
        return call(action,ok,id='steam',folder=row['id'],choice=row['choice'],revision=result['revision'])
    # Seed the real single-slot writer and a second game's existing removal marker.
    id1,id2=(g['uuid'] for g in games[:2])
    package=json.loads((Path(__file__).parent/'fixtures/packages/launcher-icons.json').read_bytes())
    encoded=package['records'][0]['images']['icon']
    configured.write_bytes(base64.b64decode(encoded))
    view=call('media',uuid=id1)
    call('media-save',uuid=id1,role='icon',choice='local',image=encoded,revision=view['revision'],media_revision=view['media_revision'])
    image=root/'artwork/v1'/id1/'icon.override.png'
    receipt=image.with_name('media-icon.json')
    assert image.read_bytes()==base64.b64decode(encoded) and json.loads(receipt.read_bytes())[-1]['credit']['selection']=='local'
    removed=root/'artwork/v1'/id2/'automatic-lookup.off'
    removed.parent.mkdir(parents=True,exist_ok=True)
    removed.write_bytes(b'{"automatic_lookup":false}\n')
    assert not call('media',uuid=id2)['provider_lookup']
    protected={f:f.read_bytes() for f in (configured,image,receipt,removed)}
    if check_targets:
        targets=call('targets')['targets']
        assert set(targets)=={g['uuid'] for g in games} and len(set(targets.values()))==3
    reference.write_bytes(old_reference.read_bytes())
    assert not scan([])['fixture_launcher_access'] and not statepath.exists()
    p=call('inspect',repository='steam',index_sha256=old_pin)['candidate']
    change('install',repository='steam',index_sha256=old_pin,confirmed=p['digest'],grant=False)
    assert batch_sources()=={}
    change('grant')
    assert batch_sources()=={'steam':True}, 'Original API 1 Steam supports staged import'
    scan([10101])
    reference.write_bytes(new_reference.read_bytes())
    offer=next(x for x in call('browse')['available'] if x['id']=='steam')
    assert offer['compatible'] is True,'The shipped Steam API 4 package must be available for explicit review'
    info=call('inspect',repository='steam',index_sha256=new_pin)['candidate']
    assert info['digest']==steam_pin and info['library_folders']=='player-approved-registered-native'
    assert info['access']=='Read native Steam app manifests in additional registered folders you approve individually. All additional folders start off.'
    assert info['default_access']
    raw=(Path(json.loads(new_reference.read_bytes())['mirror'])/'packages'/(steam_pin+'.json')).read_bytes()
    for changes in ({'id':'unrelated'},{'store':'epic'},{'installations':['native','flatpak']},{'path':str(second)},
                    {'kind':'tool'},{'library_folders':'all-registered'},{'command':'anything'}):
        spec=json.loads(raw); spec.update(changes)
        invalid=json.dumps(spec).encode()
        call('inspect',False,file=base64.b64encode(invalid).decode(),pin=sha(invalid))
    rev=call('list')['revision']
    call('update',False,id='steam',revision=rev,repository='steam',index_sha256=new_pin,confirmed='0'*64)
    assert call('list')['revision']==rev
    scan([10101])
    change('update',repository='steam',index_sha256=new_pin,confirmed=steam_pin,grant=False)
    assert not call('list')['packages'][0]['granted']
    assert batch_sources()=={}
    assert not scan([])['fixture_launcher_access']
    call('steam-folders',False,id='steam')
    change('grant')
    assert not any('libraryfolders' in x for x in scan([10101])['fixture_launcher_access'])
    listing=management()
    assert len(listing['folders'])==2 and all(x['state']=='available' and not x['approved'] for x in listing['folders'])
    assert not any('volumes/' in x and 'steamapps' in x for x in listing['fixture_launcher_access'])
    first_row=pick(listing,1)
    call('approve-steam-folder',False,id='steam',folder=first_row['id'],choice=first_row['choice'],revision=listing['revision'],path=str(second))
    choice('approve-steam-folder',first_row,listing)
    assert len(json.loads(statepath.read_bytes())['packages']['steam']['steam_folders'])==1
    scan([10101,20202])
    newest=root/'another-drive'/'SteamLibrary'
    manifest(newest/'steamapps',70707)
    register(regs+[(3,newest,300)])
    assert not any('another-drive' in p for p in scan([10101,20202])['fixture_launcher_access'])
    assert pick(management(),3)['state']=='available'
    register(regs)
    listing=management()
    choice('approve-steam-folder',pick(listing,2),listing)
    scan([10101,20202,30303])
    listing=management()
    choice('remove-steam-folder',pick(listing,1),listing)
    candidates=scan([10101,30303])['steam_games']
    assert batch_sources()=={'steam':True}, 'The only connected API 4 Steam source must advertise staged import'
    reviewed=next(row for row in candidates if row['appid']=='30303')
    assert reviewed['batch_review']
    call('prepare-import',False,games=[{**reviewed,'batch_review':'unreviewed'}])
    call('prepare-import',False,games=[{**reviewed,'appid':'20202'}])
    proposed=call('prepare-import',games=[reviewed])['additions']
    assert len(proposed)==1 and proposed[0]['steam-appid']=='30303' and proposed[0]['catalog-source-id']=='steam'
    change('disable'); assert not scan([])['fixture_launcher_access']
    assert batch_sources()=={}
    call('prepare-import',False,games=[reviewed])
    change('enable'); scan([10101,30303])
    call('prepare-import',False,games=[reviewed])
    listing=management(); previous=pick(listing,2)
    moved=second.with_name('unmounted')
    second.rename(moved)
    missing=management(); assert pick(missing,2)['state']=='unavailable' and not pick(missing,2)['approved']
    scan([10101]); moved.rename(second); scan([10101])
    choice('approve-steam-folder',previous,listing,False)
    listing=management(); choice('approve-steam-folder',pick(listing,2),listing)
    register([regs[0],(2,first,201)]); scan([10101])
    register(regs); scan([10101])
    listing=management(); choice('approve-steam-folder',pick(listing,1),listing)
    first.rename(moved); first.mkdir(); manifest(first/'steamapps',90909)
    scan([10101]); first.rename(root/'replaced'); moved.rename(first)
    scan([10101])
    listing=management(); choice('approve-steam-folder',pick(listing,1),listing)
    (first/'steamapps').rename(first/'old-apps'); (first/'steamapps').symlink_to(second/'steamapps',target_is_directory=True)
    scan([10101],['volumes/Alpha/steamapps']); (first/'steamapps').unlink(); (first/'old-apps').rename(first/'steamapps')
    scan([10101])
    listing=management(); choice('approve-steam-folder',pick(listing,1),listing)
    register([]); scan([10101]); register(regs); scan([10101])
    listing=management(); choice('approve-steam-folder',pick(listing,2),listing)
    change('revoke'); assert not scan([])['fixture_launcher_access']
    assert not json.loads(statepath.read_bytes())['packages']['steam'].get('steam_folders')
    change('grant'); scan([10101])
    listing=management(); choice('approve-steam-folder',pick(listing,2),listing)
    change('remove'); scan([])
    change('install',repository='steam',index_sha256=new_pin,confirmed=steam_pin,grant=False)
    change('grant'); scan([10101])
    assert call('published')['apps']==games
    assert call('media',uuid=id1)['assets']['icon']['selection']=='local'
    assert not call('media',uuid=id2)['provider_lookup']
    if targets:
        print('PASS three distinct numeric targets and UUIDs throughout every sampled scan')
    left=home/'Games'/'SteamLibrary'
    right=root/'drive-b'/'SteamLibrary'
    manifest(left/'steamapps',50505); manifest(right/'steamapps',60606)
    register([(1,left,311),(2,right,322)])
    listing=management()
    assert len(listing['folders'])==2 and all(v['label'].startswith('SteamLibrary (') for v in listing['folders'])
    assert pick(listing,1).get('location')=='~/Games/SteamLibrary', 'Show the player the home-relative location before approval'
    assert pick(listing,2).get('location')==str(right), 'Show which other volume contains the namesake folder'
    choice('approve-steam-folder',pick(listing,2),listing)
    scan([10101,60606])
    assert all('Games/SteamLibrary/steamapps' not in path for path in scan([10101,60606])['fixture_launcher_access'])
    print('PASS displayed distinct player-reviewed locations for two folders with the same basename')
    change('remove')
    reference.write_bytes(old_reference.read_bytes())
    change('install',repository='steam',index_sha256=old_pin,confirmed=p['digest'],grant=False)
    change('grant'); change('disable')
    reference.write_bytes(new_reference.read_bytes())
    change('update',repository='steam',index_sha256=new_pin,confirmed=steam_pin,grant=False)
    inactive=call('list')['packages'][0]
    assert not inactive['enabled'] and not inactive['granted'] and not scan([])['fixture_launcher_access']
    change('enable'); scan([]); change('grant'); scan([10101])
    assert all(not row['approved'] for row in management()['folders'])
    change('revoke')
    assert batch_sources()=={}
    portable='workshop-shelf'
    for action in ('install','grant'):
        options={'repository':portable,'index_sha256':new_pin,'confirmed':new[portable]['sha256']} if action=='install' else {}
        call(action,id=portable,revision=call('list')['revision'],**options)
    assert batch_sources()=={portable:False}, 'API 2 keeps individual record review only'
    print(json.dumps({**counts,'saved_rows':len(games),'saved_library_equal':apps.read_bytes()==saved,
                      'manual_image_bytes':len(protected[image]),'manual_image_sha256':sha(protected[image]),
                      'persistent_credit_and_removed_marker_equal':all(f.read_bytes()==v for f,v in protected.items())}))
    print('PASS pinned upgrade and fresh grant, independent roots, suspend/revoke/remove, restart, changed registration, offline and replacement, unchanged saved controls')

with tempfile.TemporaryDirectory() as scratch:
    exercise(Path(scratch))
