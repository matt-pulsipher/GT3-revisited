#!/usr/bin/env python3
"""Disc-gated end-to-end validation for the deterministic replay benchmark.

Requires a GT3 disc image and a .gt3replay with an exact race recording. The replay is
copied before mutation; the input is never modified.
"""

import argparse, hashlib, json, os, shutil, struct, subprocess, sys, tempfile
from pathlib import Path


def u32(d, p, v=None):
    if v is None: return struct.unpack_from('<I', d, p)[0]
    struct.pack_into('<I', d, p, v)


def read(fmt, d, p):
    return struct.unpack_from('<' + fmt, d, p)[0], p + struct.calcsize('<' + fmt)


def rstr(d, p):
    n, p = read('H', d, p)
    return d[p:p + n], p + n


def exact_payload_span(d):
    """Return (version, ticks, exact-start, exact-end) for the documented replay layout."""
    p = 8
    ver, p = read('I', d, p)
    ticks, p = read('I', d, p)
    _, p = read('d', d, p)
    _, p = rstr(d, p); _, p = rstr(d, p)
    p += 2 + 28
    events, p = read('I', d, p)
    p += events * 33 + 8 + 8 + 12
    _, p = rstr(d, p)
    opponents, p = read('H', d, p)
    for _ in range(opponents): _, p = rstr(d, p)
    car2, p = rstr(d, p)
    p += 4 + 4
    _, p = rstr(d, p)
    p += 1 + 2 + 8 + 4
    _, p = rstr(d, p); _, p = rstr(d, p)
    p += 8
    spec, p = read('I', d, p); p += spec + 4 + 4 + 4 + 1
    if car2:
        battle, p = read('B', d, p)
        if battle:
            p += 2 + 4 + 4 + 4 + 4 + 1
            _, p = rstr(d, p); _, p = rstr(d, p)
            p += 1
            spec, p = read('I', d, p); p += spec
    if ver >= 13:
        paints, p = read('B', d, p); p += paints
    if ver >= 14:
        colors, p = read('B', d, p)
        for _ in range(colors):
            p += 1; _, p = rstr(d, p); p += 1 + 3 + 1; _, p = rstr(d, p)
    n, p = read('I', d, p)
    return ver, ticks, p, p + n


def tree_hashes(root):
    out = {}
    for p in sorted(Path(root).rglob('*')):
        rel = str(p.relative_to(root))
        runtime = rel in {'gt3r.log', 'gt3r.prev.log', 'vulkan_pipelines.cache'} or rel.startswith(('flight-recorder', 'cache/'))
        if p.is_file() and not runtime:
            out[rel] = hashlib.sha256(p.read_bytes()).hexdigest()
    return out


def load_result(path):
    try:
        with open(path, encoding='utf-8') as f: return json.load(f)
    except Exception as e:
        raise AssertionError(f'{path}: no readable benchmark JSON: {e}')


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--gt3r', dest='binary', type=Path, required=True)
    ap.add_argument('--disc', type=Path, required=True)
    ap.add_argument('--replay', type=Path, required=True)
    ap.add_argument('--workdir', type=Path, help='keep validation output here instead of a temporary directory')
    a = ap.parse_args()
    if not a.binary.is_file() or not a.disc.is_file() or not a.replay.is_file():
        raise SystemExit('binary, disc and replay must be existing files')
    tmp = None
    root = a.workdir
    if root is None:
        tmp = tempfile.TemporaryDirectory(prefix='gt3r-benchmark-validate-')
        root = Path(tmp.name)
    root.mkdir(parents=True, exist_ok=True)
    # The results in a new folder each time: a run that writes no report never finds an earlier run's.
    data, out = root / 'data', Path(tempfile.mkdtemp(prefix='results-', dir=root))
    data.mkdir(exist_ok=True)

    # A hostile inherited profile proves canonical pinning and profile neutrality.
    config = data / 'config.ini'
    config.write_text('[video]\nrender_scale = 3.50\ndynamic_resolution = on\nmsaa = 8\n'
                      '[options]\nreplay_mode = 1\nreplay_bgm = off\nmusic_source = both\n'
                      '[music]\nnext_race = same\n', encoding='utf-8')
    before = tree_hashes(data)

    def run(name, replay, extra=()):
        result = out / f'{name}.json'
        cmd = [str(a.binary), str(a.disc), '--benchmark', str(replay), '--benchmark-out', str(result),
               '--benchmark-warmup', '12', *extra]
        env = os.environ.copy(); env['GT3R_DATA_DIR'] = str(data)
        env['GT3R_RACE'] = 'quit=1,cam=0,perf=1'
        env['GT3R_NO_ENV'] = '1'
        env['GT3R_ORIGINAL_RES'] = '1'
        env['GT3R_DYN_CYCLE'] = '2'
        with open(out / f'{name}.log', 'w') as log:
            rc = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, env=env, timeout=1920).returncode
        return rc, load_result(result), result

    rc, r, path = run('positive', a.replay)
    if rc != 0: raise AssertionError(f'positive run exited {rc}')
    for key in ['benchmark', 'timing', 'replay', 'configuration', 'system', 'disc', 'mods']:
        if key not in r: raise AssertionError(f'positive result missing {key}')
    b, rep, cfg = r['benchmark'], r['replay'], r['configuration']
    checks = [
        ('valid', r.get('valid') is True),
        ('empty error', r.get('error') == ''),
        ('exact playback', rep.get('exact_playback_matches') is True),
        ('fixed forward', b.get('fixed_forward_playback') is True),
        ('input locked', b.get('input_locked') is True),
        ('render scale held', b.get('dynamic_resolution_held') is True),
        ('canonical profile', b.get('settings_profile') == 'canonical'),
        ('fixed music mode', b.get('music_mode') == 'fixed'),
        ('music pinned', cfg['music'].get('pinned_playlist') is True),
        ('music observed', cfg['music'].get('observed_playing') is True),
        ('music file', cfg['music'].get('file', '').startswith('bgm/')),
        ('write suppression', cfg['music'].get('write_suppressed') is True),
        ('replay settings', cfg.get('replay', {}).get('mode') == 0),
        ('canonical render scale', cfg['video'].get('render_scale') == 1.0),
        ('dynamic resolution off', cfg['video'].get('dynamic_resolution') is False),
        ('schema version', r.get('schema_version') == 1),
    ]
    bad = [name for name, ok in checks if not ok]
    if bad: raise AssertionError('positive validation failed: ' + ', '.join(bad))
    if tree_hashes(data) != before: raise AssertionError('benchmark changed files in the user profile')

    rc, r2, _ = run('positive_repeat', a.replay)
    if rc != 0 or not r2.get('valid'): raise AssertionError('repeat positive run failed')
    same = ['file', 'id', 'source']
    picks = [[m.get(k) for k in same] for m in (cfg['music'], r2['configuration']['music'])]
    if not all(isinstance(v, str) for v in picks[0]) or picks[0] != picks[1]:
        raise AssertionError('fixed music selection missing or changed between runs')
    for x in (rep, r2['replay']):
        h = x.get('final_hash_at_record_end')
        if not isinstance(h, str) or len(h) != 16 or h != x.get('final_hash_expected'):
            raise AssertionError(f'record-end hash {h!r} is not the expected {x.get("final_hash_expected")!r}')
    if rep['final_hash_at_record_end'] != r2['replay']['final_hash_at_record_end']:
        raise AssertionError('exact final hash changed between runs')
    for key in ['measured_frames', 'measured_sim_ticks', 'rendered_frames']:
        v = b.get(key)
        if not isinstance(v, (int, float)) or isinstance(v, bool) or v != r2['benchmark'].get(key):
            raise AssertionError(f'{key} missing or changed between repeat runs')
    writes = b.get('profile_writes', {})
    if not isinstance(writes, dict) or writes.get('config') != 'blocked' or writes.get('song_list') != 'blocked':
        raise AssertionError('profile write guards are not reported in structured form')
    if not isinstance(r['mods'].get('active'), list):
        raise AssertionError('mods.active is not an array')
    observed, first = cfg['music'].get('observed_songs'), cfg['music'].get('observed_song')
    if not isinstance(observed, list) or not observed or not isinstance(first, str) or not first or observed[0].get('song') != first:
        raise AssertionError('observed music sequence does not begin with observed_song')
    env = cfg.get('environment', {})
    if 'GT3R_RACE' not in env.get('ignored_in_benchmark', []):
        raise AssertionError('GT3R_RACE is not reported as ignored')
    for name in ['GT3R_NO_ENV', 'GT3R_ORIGINAL_RES', 'GT3R_DYN_CYCLE']:
        if name not in env.get('ignored_in_canonical', []):
            raise AssertionError(f'{name} is not reported as ignored in canonical mode')
    if tree_hashes(data) != before: raise AssertionError('repeat benchmark changed files in the user profile')

    original = a.replay.read_bytes()
    variants = {}
    def variant(name, mutate):
        d = bytearray(original); mutate(d)
        p = out / f'{name}.gt3replay'; p.write_bytes(d); variants[name] = p
    variant('bad_magic', lambda d: d.__setitem__(0, ord('X')))
    variant('too_old', lambda d: u32(d, 8, 11))
    variant('unsupported_version', lambda d: u32(d, 8, 999))
    ver, ticks, xs, xe = exact_payload_span(original)
    def one_less(d): u32(d, 12, ticks - 1)
    def one_more(d):
        u32(d, 12, ticks + 1)
        inputs = xe + ticks * 8
        d[inputs:inputs] = d[inputs - 8:inputs]
    def bad_hash(d): d.__setitem__(xe - 1, d[xe - 1] ^ 1)
    variant('input_one_less', one_less)
    variant('input_one_more', one_more)
    variant('hash_mismatch', bad_hash)

    expected = {
        'bad_magic': 'not a GT3 Revisited replay',
        'too_old': 'older version',
        'unsupported_version': 'unsupported replay version',
        'input_one_less': '',
        'input_one_more': '',
        'hash_mismatch': '',
    }
    for name, replay in variants.items():
        rc, nr, _ = run(name, replay)
        if nr.get('valid') is not False: raise AssertionError(f'{name}: unexpectedly valid')
        want = expected[name]
        if want and want not in nr.get('error', ''): raise AssertionError(f'{name}: unexpected error {nr.get("error")!r}')
        if tree_hashes(data) != before: raise AssertionError(f'{name}: negative benchmark changed the user profile')

    print(f'benchmark validation passed: positive exact replay, repeat determinism, profile neutrality, {len(variants)} negative cases')
    print(f'output: {out}')
    if tmp: tmp.cleanup()
    return 0


if __name__ == '__main__':
    try: sys.exit(main())
    except (AssertionError, subprocess.TimeoutExpired, ValueError, struct.error) as e:
        raise SystemExit(f'benchmark validation failed: {e}')
