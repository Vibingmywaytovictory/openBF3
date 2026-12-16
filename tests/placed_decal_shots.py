import sys

from look_shot_colours import read_png

CHANGED_FLOOR = 8
CHANGED_SHARE = 0.15
HALF = 16


def changed_share(on, off, x, y):
    width, height, channels_on, rows_on = on
    _, _, channels_off, rows_off = off
    total = changed = 0
    for py in range(max(0, y - HALF), min(height, y + HALF)):
        for px in range(max(0, x - HALF), min(width, x + HALF)):
            a = rows_on[py][px * channels_on:px * channels_on + 3]
            b = rows_off[py][px * channels_off:px * channels_off + 3]
            threshold = max(CHANGED_FLOOR, CHANGED_SHARE * max(b))
            total += 1
            changed += 1 if max(abs(a[k] - b[k]) for k in range(3)) > threshold else 0
    return changed / float(total) if total else 0.0


def main(argv):
    if len(argv) != 5:
        print('usage: placed_decal_shots.py <min-changed-share> <on-dir> <off-dir> <points-file>')
        return 2
    limit = float(argv[1])
    failed = False
    with open(argv[4]) as f:
        views = [line.rstrip('\n').split('|') for line in f if '|' in line]
    if not views:
        print('placed decal shots: no view with projected points')
        return 1
    for name, points in views:
        on = read_png(argv[2] + '/' + name)
        off = read_png(argv[3] + '/' + name)
        if on[:2] != off[:2]:
            print('placed decal shot %s: the shots differ in size' % name)
            failed = True
            continue
        best = None
        for p in points.split():
            if p == 'behind':
                continue
            x, y = (int(float(v)) for v in p.split(','))
            if 0 <= x < on[0] and 0 <= y < on[1]:
                share = changed_share(on, off, x, y)
                best = share if best is None else max(best, share)
        ok = best is not None and best >= limit
        failed = failed or not ok
        print('placed decal shot %s: %s of the pixels around the decal change when placed decals are drawn '
              '(at least %.2f) %s' % (name, '-' if best is None else '%.3f' % best, limit, 'ok' if ok else 'FAIL'))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
