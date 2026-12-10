import sys

from look_shot_colours import read_png


def mean_delta(path_a, path_b):
    wa, ha, ca, ra = read_png(path_a)
    wb, hb, cb, rb = read_png(path_b)
    if (wa, ha) != (wb, hb):
        raise ValueError('%s and %s differ in size' % (path_a, path_b))
    total = 0
    for la, lb in zip(ra, rb):
        for x in range(wa):
            a, b = x * ca, x * cb
            total += abs(la[a] - lb[b]) + abs(la[a + 1] - lb[b + 1]) + abs(la[a + 2] - lb[b + 2])
    return total / (3.0 * wa * ha)


def main(argv):
    if len(argv) != 4:
        print('usage: look_shot_delta.py <on.png> <repeat.png> <off.png>')
        return 2
    repeat = mean_delta(argv[1], argv[2])
    toggled = mean_delta(argv[1], argv[3])
    moved = toggled > repeat
    print('look shot delta: mean change %.4f with the term switched off, %.4f between two runs with it on %s'
          % (toggled, repeat, 'ok' if moved else 'FAIL'))
    return 0 if moved else 1


if __name__ == '__main__':
    sys.exit(main(sys.argv))
