<?php
/**
 * Reseller accounts: load, save, find by API key.
 * Stored in dataDir/reseller_accounts.json.
 * Uses flock for concurrent access safety.
 */
declare(strict_types=1);

const RESELLER_API_KEY_PREFIX = 'res-';
const RESELLER_API_KEY_LEN = 32;

function reseller_hash_api_key(string $key): string {
    return hash('sha256', $key);
}

function reseller_generate_api_key(): string {
    return RESELLER_API_KEY_PREFIX . bin2hex(random_bytes(RESELLER_API_KEY_LEN / 2));
}

function reseller_accounts_path(string $dataDir): string {
    return $dataDir . DIRECTORY_SEPARATOR . 'reseller_accounts.json';
}

function reseller_load_accounts(string $dataDir): array {
    $p = reseller_accounts_path($dataDir);
    if (!is_file($p)) return [];
    $raw = @file_get_contents($p);
    if ($raw === false) return [];
    $arr = json_decode($raw, true);
    return is_array($arr) ? $arr : [];
}

function reseller_save_accounts(string $dataDir, array $accounts): void {
    $p = reseller_accounts_path($dataDir);
    if (!is_dir($dataDir)) {
        @mkdir($dataDir, 0755, true);
    }
    file_put_contents($p, json_encode($accounts, JSON_PRETTY_PRINT | JSON_UNESCAPED_SLASHES), LOCK_EX);
}

/** Load accounts from an open file handle (must be locked). */
function reseller_load_accounts_from_handle($fp): array {
    rewind($fp);
    $raw = stream_get_contents($fp);
    if ($raw === false || $raw === '') return [];
    $arr = json_decode($raw, true);
    return is_array($arr) ? $arr : [];
}

/** Save accounts to an open file handle (must be locked). */
function reseller_save_accounts_to_handle($fp, array $accounts): void {
    $json = json_encode($accounts, JSON_PRETTY_PRINT | JSON_UNESCAPED_SLASHES);
    ftruncate($fp, 0);
    rewind($fp);
    fwrite($fp, $json);
}

/** Run a function with exclusive lock on reseller accounts file. Read/modify/write uses the same handle. */
function reseller_with_accounts_lock(string $dataDir, callable $fn) {
    $p = reseller_accounts_path($dataDir);
    if (!is_dir($dataDir)) {
        @mkdir($dataDir, 0755, true);
    }
    if (!is_file($p)) {
        file_put_contents($p, '[]', LOCK_EX);
    }
    $fp = fopen($p, 'r+');
    if (!$fp || !flock($fp, LOCK_EX)) {
        if ($fp) fclose($fp);
        throw new RuntimeException('Could not lock reseller accounts file.');
    }
    try {
        return $fn($fp);
    } finally {
        flock($fp, LOCK_UN);
        fclose($fp);
    }
}

function reseller_find_by_api_key(string $dataDir, string $apiKey): ?array {
    $key = trim($apiKey);
    if ($key === '' || substr($key, 0, strlen(RESELLER_API_KEY_PREFIX)) !== RESELLER_API_KEY_PREFIX || strlen($key) !== strlen(RESELLER_API_KEY_PREFIX) + RESELLER_API_KEY_LEN) {
        return null;
    }
    $hash = reseller_hash_api_key($key);
    $accounts = reseller_load_accounts($dataDir);
    foreach ($accounts as $a) {
        if (($a['apiKeyHash'] ?? '') === $hash) return $a;
    }
    return null;
}

/** Find reseller account by email (for logged-in portal users). */
function reseller_find_by_email(string $dataDir, string $email): ?array {
    $normalized = strtolower(trim($email));
    if ($normalized === '') return null;
    $accounts = reseller_load_accounts($dataDir);
    foreach ($accounts as $a) {
        if (strtolower($a['email'] ?? '') === $normalized) return $a;
    }
    return null;
}

function reseller_normalize_price_overrides($po): ?array {
    if (!is_array($po)) return null;
    $out = [];
    foreach ($po as $k => $v) {
        if (is_string($k) && $v !== null && $v !== '' && is_numeric($v)) {
            $out[$k] = (int) $v;
        }
    }
    return $out ?: null;
}

function reseller_create_account(string $dataDir, array $opts): array {
    return reseller_with_accounts_lock($dataDir, function ($fp) use ($opts) {
        $email = strtolower(trim($opts['email'] ?? ''));
        $accounts = reseller_load_accounts_from_handle($fp);
        foreach ($accounts as $a) {
            if (($a['email'] ?? '') === $email) {
                return ['error' => 'Reseller account already exists for this email.'];
            }
        }
        $apiKey = reseller_generate_api_key();
        $priceOverrides = reseller_normalize_price_overrides($opts['priceOverrides'] ?? null);
        $account = [
            'id' => 'resacc-' . bin2hex(random_bytes(8)),
            'applicationId' => $opts['applicationId'] ?? null,
            'email' => $email,
            'companyName' => trim($opts['companyName'] ?? ''),
            'apiKeyHash' => reseller_hash_api_key($apiKey),
            'apiKeyPrefix' => substr($apiKey, 0, 12) . '...',
            'priceCentsOverride' => isset($opts['priceCentsOverride']) ? (int) $opts['priceCentsOverride'] : null,
            'priceOverrides' => $priceOverrides,
            'tier' => 1,
            'totalSalesCents' => 0,
            'createdAt' => gmdate('Y-m-d\TH:i:s\Z'),
        ];
        $accounts[] = $account;
        reseller_save_accounts_to_handle($fp, $accounts);
        return ['account' => $account, 'apiKey' => $apiKey];
    });
}

/** Update reseller pricing. */
function reseller_update_pricing(string $dataDir, string $accountId, array $opts): array {
    return reseller_with_accounts_lock($dataDir, function ($fp) use ($accountId, $opts) {
        $accounts = reseller_load_accounts_from_handle($fp);
        $idx = null;
        foreach ($accounts as $i => $a) {
            if (($a['id'] ?? '') === $accountId) {
                $idx = $i;
                break;
            }
        }
        if ($idx === null) return ['error' => 'Reseller account not found.'];
        if (array_key_exists('priceCentsOverride', $opts)) {
            $accounts[$idx]['priceCentsOverride'] = $opts['priceCentsOverride'] !== null ? (int) $opts['priceCentsOverride'] : null;
        }
        if (array_key_exists('priceOverrides', $opts)) {
            $po = reseller_normalize_price_overrides($opts['priceOverrides']);
            $accounts[$idx]['priceOverrides'] = $po;
        }
        reseller_save_accounts_to_handle($fp, $accounts);
        return ['account' => $accounts[$idx]];
    });
}

/** Regenerate API key for a reseller account. Returns new key or error. */
function reseller_regenerate_api_key(string $dataDir, string $accountId): array {
    return reseller_with_accounts_lock($dataDir, function ($fp) use ($accountId) {
        $accounts = reseller_load_accounts_from_handle($fp);
        $idx = null;
        foreach ($accounts as $i => $a) {
            if (($a['id'] ?? '') === $accountId) {
                $idx = $i;
                break;
            }
        }
        if ($idx === null) {
            return ['error' => 'Reseller account not found.'];
        }
        $apiKey = reseller_generate_api_key();
        $accounts[$idx]['apiKeyHash'] = reseller_hash_api_key($apiKey);
        $accounts[$idx]['apiKeyPrefix'] = substr($apiKey, 0, 12) . '...';
        reseller_save_accounts_to_handle($fp, $accounts);
        return ['apiKey' => $apiKey];
    });
}

function reseller_list_accounts(string $dataDir): array {
    $accounts = reseller_load_accounts($dataDir);
    return array_map(function ($a) {
        return [
            'id' => $a['id'] ?? '',
            'applicationId' => $a['applicationId'] ?? null,
            'email' => $a['email'] ?? '',
            'companyName' => $a['companyName'] ?? '',
            'apiKeyPrefix' => $a['apiKeyPrefix'] ?? '',
            'priceCentsOverride' => $a['priceCentsOverride'] ?? null,
            'priceOverrides' => $a['priceOverrides'] ?? null,
            'tier' => max(1, min(3, (int) ($a['tier'] ?? 1))),
            'totalSalesCents' => (int) ($a['totalSalesCents'] ?? 0),
            'createdAt' => $a['createdAt'] ?? '',
        ];
    }, $accounts);
}

/** Tier targets (total sales cents) to reach next tier. tier 1 = 0, tier 2 = $500, tier 3 = $2000. */
const RESELLER_TIER_TARGETS = [1 => 0, 2 => 50000, 3 => 200000];

/** Tier discount % (0-100). tier 1 = 20% off, tier 2 = 30% off, tier 3 = 40% off. */
const RESELLER_TIER_DISCOUNTS = [1 => 20, 2 => 30, 3 => 40];

/** Get reseller price for a plan (cents). Uses priceOverrides[planId], priceCentsOverride, or tier discount. */
function reseller_get_price_for_plan(?array $account, string $planId, ?int $listPriceCents): ?int {
    if (!$account || $listPriceCents === null || $listPriceCents <= 0) return $listPriceCents;
    $po = $account['priceOverrides'] ?? null;
    if (is_array($po) && isset($po[$planId])) return (int) $po[$planId];
    if (isset($account['priceCentsOverride']) && $account['priceCentsOverride'] !== null) return (int) $account['priceCentsOverride'];
    $tier = max(1, min(3, (int) ($account['tier'] ?? 1)));
    $discount = RESELLER_TIER_DISCOUNTS[$tier] ?? 20;
    return (int) round($listPriceCents * (1 - $discount / 100));
}

/** Add sale to reseller account and check tier upgrade. Returns updated account. */
function reseller_add_sale(string $dataDir, string $accountId, int $saleCents): ?array {
    return reseller_with_accounts_lock($dataDir, function ($fp) use ($accountId, $saleCents) {
        $accounts = reseller_load_accounts_from_handle($fp);
        $idx = null;
        foreach ($accounts as $i => $a) {
            if (($a['id'] ?? '') === $accountId) {
                $idx = $i;
                break;
            }
        }
        if ($idx === null) return null;
        $total = (int) ($accounts[$idx]['totalSalesCents'] ?? 0) + $saleCents;
        $accounts[$idx]['totalSalesCents'] = $total;
        $currentTier = max(1, min(3, (int) ($accounts[$idx]['tier'] ?? 1)));
        foreach ([2, 3] as $nextTier) {
            if ($nextTier > $currentTier && $total >= (RESELLER_TIER_TARGETS[$nextTier] ?? 0)) {
                $accounts[$idx]['tier'] = $nextTier;
                $currentTier = $nextTier;
            }
        }
        reseller_save_accounts_to_handle($fp, $accounts);
        return $accounts[$idx];
    });
}
