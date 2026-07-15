<?php
/**
 * Allowlist validation to prevent probing and injection.
 * Reject unknown values early; only accept explicitly allowed patterns.
 */
declare(strict_types=1);

const VALID_DOC_SECTIONS = ['overview', 'agent', 'manager', 'portal', 'licensing', 'faq', 'recovery', 'flashback', 'roadmap', 'api', 'admin-cli', 'getting-started'];
const DOC_SECTION_ALIASES = ['licencing' => 'licensing'];
const VALID_PAGES = ['landing', 'docs', 'login', 'signup', 'store', 'account', 'support', 'alerts', 'reset-password', 'coming-soon', 'downloads', 'user-agreement', 'refund-policy', 'refund-policy-text', 'privacy', 'terms', 'health', 'healthz', 'admin', 'analytics', 'reseller-faq', 'reseller-signup', 'nonprofit-signup', 'oops', 'oauth', 'legal'];
const VALID_PRODUCT_TYPES = ['agent', 'manager', 'rescue', 'other'];
const VALID_EXTENSIONS = ['msi', 'exe', 'iso', 'img', 'zip'];

/** Doc section for /docs/:section. Rejects path traversal, XSS probes, etc. */
function validation_doc_section(?string $value): string {
    if ($value === null || $value === '') return 'overview';
    $v = strtolower(trim(preg_replace('/[^a-z0-9-]/', '', $value)));
    if (isset(DOC_SECTION_ALIASES[$v])) return DOC_SECTION_ALIASES[$v];
    return in_array($v, VALID_DOC_SECTIONS, true) ? $v : 'overview';
}

/** Page for router. Returns null for unknown (caller should 404). */
function validation_page(?string $value): ?string {
    if ($value === null || $value === '') return 'landing';
    $v = strtolower(trim(preg_replace('/[^a-z0-9-]/', '', $value)));
    return in_array($v, VALID_PAGES, true) ? $v : null;
}

/** Version for download path. Digits and dots only. */
function validation_version(?string $value): ?string {
    if ($value === null || $value === '') return null;
    $v = trim($value);
    if (strlen($v) > 32) return null;
    return preg_match('/^[\d.]+$/', $v) ? $v : null;
}

/** Product type. */
function validation_product_type(?string $value): string {
    if ($value === null || $value === '') return 'agent';
    $v = strtolower(preg_replace('/[^a-z]/', '', $value));
    return in_array($v, VALID_PRODUCT_TYPES, true) ? $v : 'agent';
}

/** File extension. */
function validation_ext(?string $value): string {
    if ($value === null || $value === '') return 'msi';
    $v = strtolower(preg_replace('/[^a-z0-9]/', '', $value));
    return in_array($v, VALID_EXTENSIONS, true) ? $v : 'msi';
}

/** Max release file size in bytes (512 MB). */
const RELEASE_UPLOAD_MAX_BYTES = 512 * 1024 * 1024;

/** Human-readable messages for PHP upload error codes. */
const UPLOAD_ERR_MESSAGES = [
    UPLOAD_ERR_INI_SIZE => 'File exceeds upload_max_filesize in php.ini.',
    UPLOAD_ERR_FORM_SIZE => 'File exceeds form MAX_FILE_SIZE.',
    UPLOAD_ERR_PARTIAL => 'File was only partially uploaded.',
    UPLOAD_ERR_NO_FILE => 'No file was uploaded.',
    UPLOAD_ERR_NO_TMP_DIR => 'Missing temporary folder on server.',
    UPLOAD_ERR_CANT_WRITE => 'Failed to write file to disk.',
    UPLOAD_ERR_EXTENSION => 'A PHP extension stopped the upload.',
];

/**
 * Validate release file upload. Returns ['ok' => true] or ['ok' => false, 'error' => '...'].
 * Checks: extension allowlist, size limit, filename (no path traversal or null bytes).
 */
function validation_release_upload(array $file): array {
    $err = (int) ($file['error'] ?? UPLOAD_ERR_NO_FILE);
    if ($err !== UPLOAD_ERR_OK) {
        $msg = UPLOAD_ERR_MESSAGES[$err] ?? 'Upload failed (error ' . $err . ').';
        if ($err === UPLOAD_ERR_INI_SIZE) {
            $max = ini_get('upload_max_filesize');
            $msg .= $max ? ' Limit: ' . $max . '.' : '';
        }
        return ['ok' => false, 'error' => $msg];
    }
    $name = (string) ($file['name'] ?? '');
    if (strpos($name, "\0") !== false || strpos($name, '..') !== false || preg_match('#[/\\\\]#', $name)) {
        return ['ok' => false, 'error' => 'Invalid filename.'];
    }
    $ext = strtolower(pathinfo($name, PATHINFO_EXTENSION) ?: '');
    if ($ext === '' || !in_array($ext, VALID_EXTENSIONS, true)) {
        return ['ok' => false, 'error' => 'Allowed extensions: ' . implode(', ', VALID_EXTENSIONS) . '.'];
    }
    $size = (int) ($file['size'] ?? 0);
    if ($size <= 0 || $size > RELEASE_UPLOAD_MAX_BYTES) {
        return ['ok' => false, 'error' => 'File must be 1 byte to 512 MB.'];
    }
    return ['ok' => true];
}

/**
 * Check that $filePath (realpath result) is under $dirPath (realpath result).
 * Prevents "D:\data" from matching "D:\data2\..." on Windows.
 * Handles both / and \ since realpath returns OS-native separators.
 */
function validation_path_under(string $realFile, string $realDir): bool {
    if ($realFile === $realDir) return true;
    $len = strlen($realDir);
    if ($len === 0) return false;
    $next = $realFile[$len] ?? '';
    return ($next === '/' || $next === '\\') && strpos($realFile, $realDir) === 0;
}

/**
 * Allowed first path segment for redirects (login, MFA, gate).
 * Restricts post-login redirect to app pages only.
 */
const ALLOWED_REDIRECT_FIRST_SEGMENTS = ['landing', 'docs', 'login', 'signup', 'store', 'account', 'support', 'alerts', 'reset-password', 'coming-soon', 'downloads', 'user-agreement', 'refund-policy', 'refund-policy-text', 'privacy', 'terms', 'health', 'healthz', 'admin', 'analytics', 'reseller-faq', 'reseller-signup', 'nonprofit-signup', 'oops', 'oauth', 'legal'];

/**
 * Validate redirect path for login/MFA API. Returns the path if allowed, null otherwise.
 * Rejects //, \, : and allows only paths whose first segment is in ALLOWED_REDIRECT_FIRST_SEGMENTS.
 */
function validation_redirect_path(?string $path): ?string {
    if ($path === null || $path === '') return null;
    $p = '/' . trim((string) $path, '/');
    if ($p === '/') return '/';
    if (strpos($p, '//') !== false || strpos($p, '\\') !== false || strpos($p, ':') !== false) {
        return null;
    }
    $segments = array_values(array_filter(explode('/', trim($p, '/')), fn ($s) => $s !== ''));
    $first = $segments[0] ?? '';
    if ($first === '') return '/';
    $firstLower = strtolower($first);
    return in_array($firstLower, ALLOWED_REDIRECT_FIRST_SEGMENTS, true) ? $p : null;
}

/**
 * Validate path for gate (staging) redirect. Returns path if allowed, else '/'.
 */
function validation_gate_redirect_path(?string $path): string {
    $valid = validation_redirect_path($path);
    return $valid !== null ? $valid : '/';
}

/**
 * Default password validation rules. Override via config 'password_rules'.
 * min_length: int, max_length: int, require_upper: bool, require_lower: bool, require_digit: bool, require_symbol: bool
 */
const PASSWORD_DEFAULT_MIN = 8;
const PASSWORD_DEFAULT_MAX = 256;
const PASSWORD_DEFAULT_REQUIRE_UPPER = true;
const PASSWORD_DEFAULT_REQUIRE_LOWER = true;
const PASSWORD_DEFAULT_REQUIRE_DIGIT = true;
const PASSWORD_DEFAULT_REQUIRE_SYMBOL = false;

/**
 * Validate password against configurable rules.
 * @param string $password Raw password
 * @param array|null $rules Optional override. Keys: min_length, max_length, require_upper, require_lower, require_digit, require_symbol
 * @return array ['ok' => true] or ['ok' => false, 'error' => 'message']
 */
function validation_password(string $password, ?array $rules = null): array {
    $min = (int) ($rules['min_length'] ?? PASSWORD_DEFAULT_MIN);
    $max = (int) ($rules['max_length'] ?? PASSWORD_DEFAULT_MAX);
    $requireUpper = ($rules['require_upper'] ?? PASSWORD_DEFAULT_REQUIRE_UPPER) !== false;
    $requireLower = ($rules['require_lower'] ?? PASSWORD_DEFAULT_REQUIRE_LOWER) !== false;
    $requireDigit = ($rules['require_digit'] ?? PASSWORD_DEFAULT_REQUIRE_DIGIT) !== false;
    $requireSymbol = !empty($rules['require_symbol']);

    if (strlen($password) < $min) {
        return ['ok' => false, 'error' => 'Password must be at least ' . $min . ' characters.'];
    }
    if (strlen($password) > $max) {
        return ['ok' => false, 'error' => 'Password must be no more than ' . $max . ' characters.'];
    }
    if ($requireUpper && !preg_match('/[A-Z]/', $password)) {
        return ['ok' => false, 'error' => 'Password must contain at least one uppercase letter.'];
    }
    if ($requireLower && !preg_match('/[a-z]/', $password)) {
        return ['ok' => false, 'error' => 'Password must contain at least one lowercase letter.'];
    }
    if ($requireDigit && !preg_match('/\d/', $password)) {
        return ['ok' => false, 'error' => 'Password must contain at least one digit.'];
    }
    if ($requireSymbol && !preg_match('/[^A-Za-z0-9]/', $password)) {
        return ['ok' => false, 'error' => 'Password must contain at least one symbol (e.g. !@#$%).'];
    }
    return ['ok' => true];
}

/**
 * Validate email. Returns normalized (trimmed, lowercase) email if valid, null otherwise.
 */
function validation_email(?string $value): ?string {
    if ($value === null || $value === '') return null;
    $v = strtolower(trim($value));
    if (strlen($v) > 254) return null;
    return preg_match('/^[^\s@]+@[^\s@]+\.[^\s@]+$/', $v) ? $v : null;
}

/**
 * Validate alphanumeric (a-z, A-Z, 0-9 only). Returns value if valid, null otherwise.
 */
function validation_alpha_num(?string $value, int $maxLen = 64): ?string {
    if ($value === null || $value === '') return null;
    $v = trim($value);
    if (strlen($v) > $maxLen) return null;
    return preg_match('/^[a-zA-Z0-9]+$/', $v) ? $v : null;
}

/**
 * Validate alphanumeric with spaces. Returns value if valid, null otherwise.
 */
function validation_alpha_num_space(?string $value, int $maxLen = 256): ?string {
    if ($value === null || $value === '') return null;
    $v = trim($value);
    if (strlen($v) > $maxLen) return null;
    return preg_match('/^[a-zA-Z0-9\s]+$/', $v) ? $v : null;
}

/**
 * Validate numeric (digits only). Returns value if valid, null otherwise.
 */
function validation_num(?string $value, int $maxLen = 32): ?string {
    if ($value === null || $value === '') return null;
    $v = trim($value);
    if (strlen($v) > $maxLen) return null;
    return preg_match('/^\d+$/', $v) ? $v : null;
}

/**
 * Get password rules for client-side validation. Returns array suitable for JSON.
 */
function validation_password_rules_for_client(?array $rules = null): array {
    return [
        'min_length' => (int) ($rules['min_length'] ?? PASSWORD_DEFAULT_MIN),
        'max_length' => (int) ($rules['max_length'] ?? PASSWORD_DEFAULT_MAX),
        'require_upper' => ($rules['require_upper'] ?? PASSWORD_DEFAULT_REQUIRE_UPPER) !== false,
        'require_lower' => ($rules['require_lower'] ?? PASSWORD_DEFAULT_REQUIRE_LOWER) !== false,
        'require_digit' => ($rules['require_digit'] ?? PASSWORD_DEFAULT_REQUIRE_DIGIT) !== false,
        'require_symbol' => !empty($rules['require_symbol']),
    ];
}
