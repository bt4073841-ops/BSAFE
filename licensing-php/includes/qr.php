<?php
/**
 * Minimal, dependency-free QR Code generator (ISO/IEC 18004) rendered to SVG.
 *
 * Scope: byte mode, error-correction level M, versions 1-10 (enough for
 * otpauth:// provisioning URIs). Implements GF(256) Reed-Solomon, multi-block
 * interleaving, alignment patterns, format/version info, and mask selection.
 *
 * This is intended for rendering an authenticator-app QR without any external
 * dependency or network call (the TOTP secret must never leave the server).
 * Manual key entry is always offered as a fallback, so a rendering failure
 * never blocks enrollment.
 */
declare(strict_types=1);

/** EC level M block layout per version: [ecCodewordsPerBlock, [[blockCount, dataCodewords], ...]]. */
function qr_ecm_table(): array {
    return [
        1  => [10, [[1, 16]]],
        2  => [16, [[1, 28]]],
        3  => [26, [[1, 44]]],
        4  => [18, [[2, 32]]],
        5  => [24, [[2, 43]]],
        6  => [16, [[4, 27]]],
        7  => [18, [[4, 31]]],
        8  => [22, [[2, 38], [2, 39]]],
        9  => [22, [[3, 36], [2, 37]]],
        10 => [26, [[4, 43], [1, 44]]],
    ];
}

/** Alignment-pattern centre coordinates per version. */
function qr_alignment_positions(int $ver): array {
    $map = [
        1 => [], 2 => [6, 18], 3 => [6, 22], 4 => [6, 26], 5 => [6, 30],
        6 => [6, 34], 7 => [6, 22, 38], 8 => [6, 24, 42], 9 => [6, 26, 46], 10 => [6, 28, 50],
    ];
    return $map[$ver] ?? [];
}

/** 18-bit version information (BCH) for versions >= 7. */
function qr_version_info(int $ver): int {
    $map = [7 => 0x07C94, 8 => 0x085BC, 9 => 0x09A99, 10 => 0x0A4D3];
    return $map[$ver] ?? 0;
}

/** @var array{0:int[],1:int[]}|null Cached GF(256) exp/log tables. */
$GLOBALS['__qr_gf'] = null;

function qr_gf(): array {
    if ($GLOBALS['__qr_gf'] !== null) {
        return $GLOBALS['__qr_gf'];
    }
    $exp = array_fill(0, 512, 0);
    $log = array_fill(0, 256, 0);
    $x = 1;
    for ($i = 0; $i < 255; $i++) {
        $exp[$i] = $x;
        $log[$x] = $i;
        $x <<= 1;
        if ($x & 0x100) {
            $x ^= 0x11D;
        }
    }
    for ($i = 255; $i < 512; $i++) {
        $exp[$i] = $exp[$i - 255];
    }
    $GLOBALS['__qr_gf'] = [$exp, $log];
    return $GLOBALS['__qr_gf'];
}

function qr_gf_mul(int $a, int $b): int {
    if ($a === 0 || $b === 0) {
        return 0;
    }
    [$exp, $log] = qr_gf();
    return $exp[$log[$a] + $log[$b]];
}

/** Reed-Solomon EC codewords for a block of data codewords. */
function qr_rs_ec(array $data, int $ecLen): array {
    [$exp, $log] = qr_gf();
    // Generator polynomial coefficients.
    $gen = [1];
    for ($i = 0; $i < $ecLen; $i++) {
        $next = array_fill(0, count($gen) + 1, 0);
        foreach ($gen as $j => $coef) {
            $next[$j] ^= $coef;
            $next[$j + 1] ^= qr_gf_mul($coef, $exp[$i]);
        }
        $gen = $next;
    }
    $res = array_merge($data, array_fill(0, $ecLen, 0));
    $dataLen = count($data);
    for ($i = 0; $i < $dataLen; $i++) {
        $coef = $res[$i];
        if ($coef !== 0) {
            for ($j = 0; $j < count($gen); $j++) {
                $res[$i + $j] ^= qr_gf_mul($gen[$j], $coef);
            }
        }
    }
    return array_slice($res, $dataLen);
}

/** Choose the smallest version (1-10, EC-M) that fits $len bytes in byte mode. */
function qr_pick_version(int $len): int {
    $table = qr_ecm_table();
    for ($ver = 1; $ver <= 10; $ver++) {
        [$ecPer, $groups] = $table[$ver];
        $dataCodewords = 0;
        foreach ($groups as [$cnt, $dc]) {
            $dataCodewords += $cnt * $dc;
        }
        $cci = $ver <= 9 ? 8 : 16;
        $capacity = intdiv($dataCodewords * 8 - 4 - $cci, 8);
        if ($len <= $capacity) {
            return $ver;
        }
    }
    return 0;
}

/** Encode payload into the full (interleaved) codeword stream for the version. */
function qr_build_codewords(string $data, int $ver): array {
    $table = qr_ecm_table();
    [$ecPer, $groups] = $table[$ver];

    // Bit stream: byte mode indicator (0100), char count, data bytes.
    $bits = '0100';
    $cci = $ver <= 9 ? 8 : 16;
    $bits .= str_pad(decbin(strlen($data)), $cci, '0', STR_PAD_LEFT);
    for ($i = 0, $n = strlen($data); $i < $n; $i++) {
        $bits .= str_pad(decbin(ord($data[$i])), 8, '0', STR_PAD_LEFT);
    }

    $totalData = 0;
    foreach ($groups as [$cnt, $dc]) {
        $totalData += $cnt * $dc;
    }
    $capacityBits = $totalData * 8;

    // Terminator (up to 4 zero bits) then pad to a byte boundary.
    $bits .= str_repeat('0', min(4, $capacityBits - strlen($bits)));
    if (strlen($bits) % 8 !== 0) {
        $bits .= str_repeat('0', 8 - (strlen($bits) % 8));
    }
    // Pad bytes alternate 0xEC / 0x11.
    $pad = ['11101100', '00010001'];
    $pi = 0;
    while (strlen($bits) < $capacityBits) {
        $bits .= $pad[$pi % 2];
        $pi++;
    }

    // Split into data codewords.
    $allData = [];
    for ($i = 0; $i < $capacityBits; $i += 8) {
        $allData[] = bindec(substr($bits, $i, 8));
    }

    // Split into blocks, compute EC per block.
    $dataBlocks = [];
    $ecBlocks = [];
    $offset = 0;
    foreach ($groups as [$cnt, $dc]) {
        for ($b = 0; $b < $cnt; $b++) {
            $blockData = array_slice($allData, $offset, $dc);
            $offset += $dc;
            $dataBlocks[] = $blockData;
            $ecBlocks[] = qr_rs_ec($blockData, $ecPer);
        }
    }

    // Interleave data codewords, then EC codewords.
    $result = [];
    $maxData = 0;
    foreach ($dataBlocks as $blk) {
        $maxData = max($maxData, count($blk));
    }
    for ($i = 0; $i < $maxData; $i++) {
        foreach ($dataBlocks as $blk) {
            if ($i < count($blk)) {
                $result[] = $blk[$i];
            }
        }
    }
    for ($i = 0; $i < $ecPer; $i++) {
        foreach ($ecBlocks as $blk) {
            $result[] = $blk[$i];
        }
    }
    return $result;
}

/** Build finder + separators + timing + alignment + reserved areas. Returns [matrix, reserved]. */
function qr_function_matrix(int $ver): array {
    $size = 17 + 4 * $ver;
    $m = [];
    $res = [];
    for ($r = 0; $r < $size; $r++) {
        $m[$r] = array_fill(0, $size, 0);
        $res[$r] = array_fill(0, $size, false);
    }

    $placeFinder = function (int $row, int $col) use (&$m, &$res, $size) {
        for ($r = -1; $r <= 7; $r++) {
            for ($c = -1; $c <= 7; $c++) {
                $rr = $row + $r;
                $cc = $col + $c;
                if ($rr < 0 || $rr >= $size || $cc < 0 || $cc >= $size) {
                    continue;
                }
                $res[$rr][$cc] = true;
                $isBorder = ($r >= 0 && $r <= 6 && ($c === 0 || $c === 6))
                    || ($c >= 0 && $c <= 6 && ($r === 0 || $r === 6));
                $isCore = ($r >= 2 && $r <= 4 && $c >= 2 && $c <= 4);
                $m[$rr][$cc] = ($isBorder || $isCore) ? 1 : 0;
            }
        }
    };
    $placeFinder(0, 0);
    $placeFinder(0, $size - 7);
    $placeFinder($size - 7, 0);

    // Timing patterns.
    for ($i = 8; $i < $size - 8; $i++) {
        $m[6][$i] = ($i % 2 === 0) ? 1 : 0;
        $res[6][$i] = true;
        $m[$i][6] = ($i % 2 === 0) ? 1 : 0;
        $res[$i][6] = true;
    }

    // Alignment patterns.
    $positions = qr_alignment_positions($ver);
    foreach ($positions as $pr) {
        foreach ($positions as $pc) {
            // Skip if overlapping a finder pattern.
            if (($pr <= 8 && $pc <= 8) || ($pr <= 8 && $pc >= $size - 9) || ($pr >= $size - 9 && $pc <= 8)) {
                continue;
            }
            for ($r = -2; $r <= 2; $r++) {
                for ($c = -2; $c <= 2; $c++) {
                    $rr = $pr + $r;
                    $cc = $pc + $c;
                    $res[$rr][$cc] = true;
                    $ring = max(abs($r), abs($c));
                    $m[$rr][$cc] = ($ring === 1) ? 0 : 1;
                }
            }
        }
    }

    // Dark module.
    $m[$size - 8][8] = 1;
    $res[$size - 8][8] = true;

    // Reserve format info areas.
    for ($i = 0; $i <= 8; $i++) {
        if ($i !== 6) {
            $res[8][$i] = true;
            $res[$i][8] = true;
        }
    }
    for ($i = 0; $i < 8; $i++) {
        $res[8][$size - 1 - $i] = true;
        $res[$size - 1 - $i][8] = true;
    }
    $res[8][$size - 8] = true;

    // Reserve version info areas (v >= 7).
    if ($ver >= 7) {
        for ($i = 0; $i < 6; $i++) {
            for ($j = 0; $j < 3; $j++) {
                $res[$i][$size - 11 + $j] = true;
                $res[$size - 11 + $j][$i] = true;
            }
        }
    }

    return [$m, $res, $size];
}

function qr_mask_condition(int $mask, int $r, int $c): bool {
    switch ($mask) {
        case 0: return ($r + $c) % 2 === 0;
        case 1: return $r % 2 === 0;
        case 2: return $c % 3 === 0;
        case 3: return ($r + $c) % 3 === 0;
        case 4: return (intdiv($r, 2) + intdiv($c, 3)) % 2 === 0;
        case 5: return (($r * $c) % 2) + (($r * $c) % 3) === 0;
        case 6: return ((($r * $c) % 2) + (($r * $c) % 3)) % 2 === 0;
        case 7: return ((($r + $c) % 2) + (($r * $c) % 3)) % 2 === 0;
    }
    return false;
}

/** Place interleaved data bits into the matrix using the given mask. */
function qr_place_data(array $m, array $res, int $size, array $codewords, int $mask): array {
    $bits = '';
    foreach ($codewords as $cw) {
        $bits .= str_pad(decbin($cw), 8, '0', STR_PAD_LEFT);
    }
    $len = strlen($bits);
    $idx = 0;
    $col = $size - 1;
    while ($col > 0) {
        if ($col === 6) {
            $col--; // skip vertical timing column
        }
        for ($i = 0; $i < $size; $i++) {
            // Upward on even column pairs, downward on odd.
            $upward = ((($size - 1 - $col) >> 1) & 1) === 0;
            $row = $upward ? $size - 1 - $i : $i;
            for ($k = 0; $k < 2; $k++) {
                $cc = $col - $k;
                if ($res[$row][$cc]) {
                    continue;
                }
                $bit = ($idx < $len) ? (int) $bits[$idx] : 0;
                $idx++;
                if (qr_mask_condition($mask, $row, $cc)) {
                    $bit ^= 1;
                }
                $m[$row][$cc] = $bit;
            }
        }
        $col -= 2;
    }
    return $m;
}

function qr_place_format(array $m, int $size, int $mask): array {
    // EC level M = 0b00; 5-bit data = (00 << 3) | mask.
    $data = $mask & 0x07;
    $bch = $data << 10;
    for ($i = 14; $i >= 10; $i--) {
        if (($bch >> $i) & 1) {
            $bch ^= 0x537 << ($i - 10);
        }
    }
    $format = (($data << 10) | $bch) ^ 0x5412;

    for ($i = 0; $i <= 14; $i++) {
        $bit = ($format >> $i) & 1;
        // First copy: vertical strip on column 8 (rows 0-8) then horizontal on row 8.
        if ($i < 6) {
            $m[$i][8] = $bit;
        } elseif ($i === 6) {
            $m[7][8] = $bit;
        } elseif ($i === 7) {
            $m[8][8] = $bit;
        } elseif ($i === 8) {
            $m[8][7] = $bit;
        } else {
            $m[8][14 - $i] = $bit;
        }
        // Second copy: row 8 (right side) then column 8 (bottom side).
        if ($i < 8) {
            $m[8][$size - 1 - $i] = $bit;
        } else {
            $m[$size - 15 + $i][8] = $bit;
        }
    }
    $m[$size - 8][8] = 1; // dark module
    return $m;
}

function qr_place_version(array $m, int $size, int $ver): array {
    if ($ver < 7) {
        return $m;
    }
    $vinfo = qr_version_info($ver);
    for ($i = 0; $i < 18; $i++) {
        $bit = ($vinfo >> $i) & 1;
        $r = intdiv($i, 3);
        $c = $i % 3;
        $m[$r][$size - 11 + $c] = $bit;
        $m[$size - 11 + $c][$r] = $bit;
    }
    return $m;
}

function qr_penalty(array $m, int $size): int {
    $penalty = 0;
    // Rule 1: runs of 5+ same-colour modules in rows and columns.
    for ($r = 0; $r < $size; $r++) {
        $runColor = -1; $runLen = 0;
        for ($c = 0; $c < $size; $c++) {
            if ($m[$r][$c] === $runColor) {
                $runLen++;
            } else {
                if ($runLen >= 5) { $penalty += 3 + ($runLen - 5); }
                $runColor = $m[$r][$c]; $runLen = 1;
            }
        }
        if ($runLen >= 5) { $penalty += 3 + ($runLen - 5); }
    }
    for ($c = 0; $c < $size; $c++) {
        $runColor = -1; $runLen = 0;
        for ($r = 0; $r < $size; $r++) {
            if ($m[$r][$c] === $runColor) {
                $runLen++;
            } else {
                if ($runLen >= 5) { $penalty += 3 + ($runLen - 5); }
                $runColor = $m[$r][$c]; $runLen = 1;
            }
        }
        if ($runLen >= 5) { $penalty += 3 + ($runLen - 5); }
    }
    // Rule 2: 2x2 blocks of same colour.
    for ($r = 0; $r < $size - 1; $r++) {
        for ($c = 0; $c < $size - 1; $c++) {
            $v = $m[$r][$c];
            if ($v === $m[$r][$c + 1] && $v === $m[$r + 1][$c] && $v === $m[$r + 1][$c + 1]) {
                $penalty += 3;
            }
        }
    }
    // Rule 3: finder-like patterns 1:1:3:1:1 (with 4 light modules on a side).
    $patterns = [[1,0,1,1,1,0,1,0,0,0,0], [0,0,0,0,1,0,1,1,1,0,1]];
    for ($r = 0; $r < $size; $r++) {
        for ($c = 0; $c < $size; $c++) {
            foreach ($patterns as $pat) {
                if ($c + 11 <= $size) {
                    $ok = true;
                    for ($k = 0; $k < 11; $k++) { if ($m[$r][$c + $k] !== $pat[$k]) { $ok = false; break; } }
                    if ($ok) { $penalty += 40; }
                }
                if ($r + 11 <= $size) {
                    $ok = true;
                    for ($k = 0; $k < 11; $k++) { if ($m[$r + $k][$c] !== $pat[$k]) { $ok = false; break; } }
                    if ($ok) { $penalty += 40; }
                }
            }
        }
    }
    // Rule 4: proportion of dark modules.
    $dark = 0;
    for ($r = 0; $r < $size; $r++) { $dark += array_sum($m[$r]); }
    $total = $size * $size;
    $percent = ($dark * 100) / $total;
    $prev = (int) (floor($percent / 5) * 5);
    $next = $prev + 5;
    $penalty += min(abs($prev - 50), abs($next - 50)) / 5 * 10;
    return (int) $penalty;
}

/**
 * Build a QR matrix (array of 0/1 rows) for the payload, or null if it does not
 * fit in versions 1-10 at EC level M.
 */
function qr_encode_matrix(string $data): ?array {
    $ver = qr_pick_version(strlen($data));
    if ($ver === 0) {
        return null;
    }
    $codewords = qr_build_codewords($data, $ver);
    $best = null;
    $bestPenalty = PHP_INT_MAX;
    for ($mask = 0; $mask < 8; $mask++) {
        [$m, $res, $size] = qr_function_matrix($ver);
        $m = qr_place_data($m, $res, $size, $codewords, $mask);
        $m = qr_place_format($m, $size, $mask);
        $m = qr_place_version($m, $size, $ver);
        $p = qr_penalty($m, $size);
        if ($p < $bestPenalty) {
            $bestPenalty = $p;
            $best = $m;
        }
    }
    return $best;
}

/** Render a QR matrix to a standalone SVG string. */
function qr_svg_from_matrix(array $matrix, int $moduleSize = 5, int $margin = 4): string {
    $size = count($matrix);
    $dim = ($size + 2 * $margin) * $moduleSize;
    $rects = '';
    for ($r = 0; $r < $size; $r++) {
        for ($c = 0; $c < $size; $c++) {
            if (!empty($matrix[$r][$c])) {
                $x = ($c + $margin) * $moduleSize;
                $y = ($r + $margin) * $moduleSize;
                $rects .= '<rect x="' . $x . '" y="' . $y . '" width="' . $moduleSize . '" height="' . $moduleSize . '"/>';
            }
        }
    }
    return '<svg xmlns="http://www.w3.org/2000/svg" width="' . $dim . '" height="' . $dim . '" viewBox="0 0 ' . $dim . ' ' . $dim . '" shape-rendering="crispEdges" role="img" aria-label="QR code">'
        . '<rect width="' . $dim . '" height="' . $dim . '" fill="#ffffff"/>'
        . '<g fill="#000000">' . $rects . '</g></svg>';
}

/** Convenience: payload -> SVG, or null if it cannot be encoded. */
function qr_svg(string $data, int $moduleSize = 5, int $margin = 4): ?string {
    $matrix = qr_encode_matrix($data);
    if ($matrix === null) {
        return null;
    }
    return qr_svg_from_matrix($matrix, $moduleSize, $margin);
}
