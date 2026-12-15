import sys

from look_shot_colours import read_png


def main(argv):
    if len(argv) < 4:
        print('usage: look_screen_effect_shots.py <with-effect.png> <effect-off.png> <view>')
        return 2
    view = argv[3]
    on = read_png(argv[1])
    off = read_png(argv[2])
    if on[0] != off[0] or on[1] != off[1]:
        print('look screen effect shots: %s: the two captures differ in size' % view)
        return 1
    width, height, channels, on_rows = on
    _, _, off_channels, off_rows = off
    changed = 0
    brighter = 0
    darker = 0
    samples = width * height * 3
    for y in range(height):
        for x in range(width * channels):
            a = on_rows[y][x]
            b = off_rows[y][x]
            if a != b:
                changed += 1
                # WHY: the lens rain adds its light over the scene; a difference of one level or more on most
                # changed samples upward is the overlay drawn, not a re-quantised copy of the scene.
                brighter += 1 if a > b else 0
                darker += 1 if a < b else 0
    share = changed / float(samples)
    print('look screen effect shots: %s: %d of %d channel samples differ with the ScreenEffect on against off '
          '(%.2f %%), %d brighter, %d darker' % (view, changed, samples, share * 100.0, brighter, darker))
    if share < 0.01:
        print('look screen effect shots: %s: the captures differ in under 1 %% of samples' % view)
        return 1
    if brighter < changed // 4:
        print('look screen effect shots: %s: too few changed samples are brighter (%d of %d)' %
              (view, brighter, changed))
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
