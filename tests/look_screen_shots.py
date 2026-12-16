import re
import sys

from look_shot_colours import read_png

HALF = 16
LOOK = re.compile(r'screen pass vignette (on: scale ([-0-9.]+) ([-0-9.]+) exponent ([-0-9.]+) colour ([-0-9.]+) '
                  r'([-0-9.]+) ([-0-9.]+) opacity ([-0-9.]+)|off), grain (on: (\d+)x(\d+) texture, colour scale '
                  r'([-0-9.]+) ([-0-9.]+) ([-0-9.]+)|off)')


def screen_pass_at(log, view, suffix='.png: free camera'):
    lines = log.splitlines()
    for i, line in enumerate(lines):
        if '[m1] shot ' in line and line.rstrip().find('/' + view + suffix) != -1:
            for later in lines[i + 1:i + 4]:
                m = LOOK.search(later)
                if m and '[m1] shot look' in later:
                    return m
    return None


def grain_centre(shown, grain_off, again):
    width, height, channels, on_rows = shown
    _, _, go_channels, go_rows = grain_off
    _, _, again_channels, again_rows = again
    half = HALF
    cx, cy = width // 2, height // 2
    static_pixels = 0
    moved = up = down = 0
    for y in range(max(0, cy - half), min(height, cy + half)):
        for x in range(max(0, cx - half), min(width, cx + half)):
            # WHY: the grain has a fixed offset, so a pixel the scene left unchanged between the two shown captures
            # isolates the grain: the grain-on capture against the same pass with grain off, which carries the same
            # re-quantisation of the screen sampler.
            if any(on_rows[y][x * channels + c] != again_rows[y][x * again_channels + c] for c in range(3)):
                continue
            static_pixels += 1
            for c in range(3):
                a = on_rows[y][x * channels + c]
                g = go_rows[y][x * go_channels + c]
                if a != g:
                    moved += 1
                    if a > g:
                        up += 1
                    else:
                        down += 1
    return dict(static_pixels=static_pixels, samples=static_pixels * 3, moved=moved, up=up, down=down)


def vignette(m, u, v):
    if m.group(2) is None:
        return (1.0, 1.0, 1.0)
    sx, sy, e = float(m.group(2)), float(m.group(3)), float(m.group(4))
    colour = (float(m.group(5)), float(m.group(6)), float(m.group(7)))
    opacity = float(m.group(8))
    rx, ry = (u - 0.5) * sx, (v - 0.5) * sy
    w = (rx * rx + ry * ry) ** e * opacity if rx or ry else 0.0
    return tuple(1.0 + w * (c - 1.0) for c in colour)


def window(shown, hidden, again, m, cx, cy, grain):
    width, height, channels, on_rows = shown
    _, _, off_channels, off_rows = hidden
    _, _, again_channels, again_rows = again
    sums = [[0.0, 0.0, 0.0, 0.0] for _ in range(3)]
    count = 0
    pixels = 0
    for y in range(max(0, cy - HALF), min(height, cy + HALF)):
        for x in range(max(0, cx - HALF), min(width, cx + HALF)):
            pixels += 1
            mul = vignette(m, (x + 0.5) / width, (y + 0.5) / height)
            # WHY: each capture rounds to a whole level (0.5 each, the hidden one scaled by the multiplier) and the
            # grain adds at most half its colour scale; nothing else may differ between the captures.
            bounds = [0.5 + 0.5 * abs(mul[c]) + 0.5 * grain[c] * 255.0 for c in range(3)]
            # WHY: a pixel the scene changed between the two shown captures (wind, clouds, the sky clock) cannot be
            # compared with the hidden one taken between them, so only still pixels count.
            still = all(abs(on_rows[y][x * channels + c] - again_rows[y][x * again_channels + c]) <=
                        1.0 + grain[c] * 255.0 for c in range(3))
            if not still:
                continue
            for c in range(3):
                a = on_rows[y][x * channels + c]
                b = off_rows[y][x * off_channels + c]
                sums[c][0] += a
                sums[c][1] += min(255.0, max(0.0, b * mul[c]))
                sums[c][2] += bounds[c]
                sums[c][3] += b
            count += 1
    if count == 0:
        return None, 0.0
    return [(s[0] / count, s[1] / count, s[2] / count, s[3] / count) for s in sums], count / pixels


def main(argv):
    if len(argv) < 4:
        print('usage: look_screen_shots.py <game-log> <shots-dir> <view>...')
        return 2
    with open(argv[1], encoding='utf-8', errors='replace') as f:
        log = f.read()
    failed = False
    for view in argv[3:]:
        m = screen_pass_at(log, view)
        if m is None:
            print('look screen shots: %s: no screen pass line at its shot' % view)
            failed = True
            continue
        grain = (0.0, 0.0, 0.0)
        if m.group(10) is not None:
            if int(m.group(10)) == 0 or int(m.group(11)) == 0:
                print('look screen shots: %s: grain on without a texture size' % view)
                failed = True
            grain = (float(m.group(12)), float(m.group(13)), float(m.group(14)))
        shown = read_png('%s/%s.png' % (argv[2], view))
        hidden = read_png('%s/%s.post_off.png' % (argv[2], view))
        again = read_png('%s/%s.post_again.png' % (argv[2], view))
        grain_off = read_png('%s/%s.grain_off.png' % (argv[2], view))
        if any(c[0] != shown[0] or c[1] != shown[1] for c in (hidden, again, grain_off)):
            print('look screen shots: %s: the captures differ in size' % view)
            failed = True
            continue
        m_off = screen_pass_at(log, view, '.grain_off.png:')
        grain_note = ''
        if m.group(10) is not None:
            if m_off is None or m_off.group(10) is not None:
                print('look screen shots: %s: the grain-off capture does not log grain off' % view)
                failed = True
                continue
            if m_off.group(1) != m.group(1):
                print('look screen shots: %s: the grain-off capture changed the vignette too' % view)
                failed = True
                continue
            stat = grain_centre(shown, grain_off, again)
            grain_note = ('; grain centre (on against grain off): %d of %d still samples moved (%d up, %d down)' %
                          (stat['moved'], stat['samples'], stat['up'], stat['down']))
            # WHY: the grain-off capture runs the same screen pass and screen sampler with only the grain term off, so
            # grain-on against it isolates the grain; the grain must move 1 % of samples and brighten 0.5 % of them.
            need_on = max(24, stat['samples'] // 100)
            need_up = max(12, stat['samples'] // 200)
            if stat['static_pixels'] < 100:
                print('look screen shots: %s: only %d still centre pixels; the grain cannot be judged' %
                      (view, stat['static_pixels']))
                failed = True
            elif stat['moved'] < need_on or stat['up'] < need_up:
                print('look screen shots: %s: the centre grain moves %d samples (%d brighter) against the grain-off '
                      'capture (need %d moved and %d brighter)' % (view, stat['moved'], stat['up'], need_on, need_up))
                failed = True
        else:
            print('look screen shots: %s: the look logs grain off; the film grain must be on' % view)
            failed = True
            if m_off is None or m_off.group(10) is not None:
                print('look screen shots: %s: no consistent grain-off capture' % view)
                failed = True
                continue
        width, height = shown[0], shown[1]
        spots = (('top left', HALF, HALF), ('top right', width - HALF, HALF), ('bottom left', HALF, height - HALF),
                 ('bottom right', width - HALF, height - HALF), ('centre', width // 2, height // 2))
        shown_by = 0.0
        report = []
        checked = 0
        for name, cx, cy in spots:
            channels, share = window(shown, hidden, again, m, cx, cy, grain)
            # WHY: where most of a window moves, its still pixels include ones that swing back (tree sway) and so
            # differ in the hidden capture; such a window is reported, not compared.
            if channels is None or share < 0.5:
                report.append('%s moving (%.0f %% still)' % (name, share * 100.0))
                continue
            checked += 1
            for c, (got, predicted, bound, before) in enumerate(channels):
                if abs(got - predicted) > bound:
                    print('look screen shots: %s %s channel %d: %.2f with the pass, %.2f predicted from %.2f without '
                          'it, bound %.2f, over %.0f %% still pixels' %
                          (view, name, c, got, predicted, before, bound, share * 100.0))
                    failed = True
                if name != 'centre':
                    shown_by = max(shown_by, abs(before - predicted) / bound)
            report.append('%s %.1f/%.1f (%.0f %% still)' % (name, sum(ch[0] for ch in channels) / 3,
                                                           sum(ch[3] for ch in channels) / 3, share * 100.0))
        print('look screen shots: %s: %s; %s; with/without the pass: %s; largest corner change %.1f bounds%s' %
              (view, 'vignette on' if m.group(2) is not None else 'vignette off',
               'grain on' if m.group(10) is not None else 'grain off', ', '.join(report), shown_by, grain_note))
        if checked < 3:
            print('look screen shots: %s: only %d of the five windows hold still; the view cannot show the pass' %
                  (view, checked))
            failed = True
        # WHY: a corner the vignette darkens by less than four bounds would pass with the pass not drawn at all.
        if m.group(2) is not None and shown_by < 4.0:
            print('look screen shots: %s: no corner shows the vignette above four bounds' % view)
            failed = True
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
