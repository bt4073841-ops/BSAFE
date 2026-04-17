<?php
/**
 * Email sending for BSAFE Licensing (PHP).
 * Uses SMTP when configured; otherwise logs codes to error_log (dev).
 * No Composer/PHPMailer required.
 *
 * Config: smtp_*, email_templates (per-purpose subject/body overrides).
 * Placeholders: {code}, {site_name}.
 *
 * Future: SMS (Twilio, etc.) and TOTP Authenticator apps (Google Authenticator, Authy)
 * would use a similar bsafe_send_mfa() abstraction with channel selection.
 */
declare(strict_types=1);

/**
 * Sanitize a value that will appear in an SMTP header (From:, To:, Subject:,
 * etc.) by stripping CR/LF and other control characters. SMTP headers are
 * line-delimited, so an unsanitized "\r\nBcc: attacker@evil" turns the
 * licensing server into a relay or silently CCs every password reset email
 * to an attacker. Callers that build raw "From: $from\r\n..." payloads MUST
 * wrap user-controlled values with this.
 */
function bsafe_email_header_sanitize(?string $v, int $maxLen = 255): string {
    if ($v === null) {
        return '';
    }
    $v = preg_replace('/[\x00-\x1f\x7f]/u', '', $v);
    $v = preg_replace('/[\x{2028}\x{2029}]/u', '', (string) $v);
    return substr(trim((string) $v), 0, $maxLen);
}

function bsafe_curl_smtp_available(): bool {
    return function_exists('curl_init')
        && function_exists('curl_setopt')
        && function_exists('curl_exec')
        && function_exists('curl_error')
        && function_exists('curl_close')
        && function_exists('curl_getinfo')
        && function_exists('curl_slist_append')
        && function_exists('curl_slist_free_all')
        && defined('CURLOPT_MAIL_FROM')
        && defined('CURLOPT_MAIL_RCPT')
        && defined('CURLOPT_USE_SSL')
        && defined('CURLINFO_RESPONSE_CODE');
}

function bsafe_send_email(string $to, string $purpose, string $code, array $cfg): void {
    $host = trim((string) ($cfg['smtp_host'] ?? ''));
    $port = (int) ($cfg['smtp_port'] ?? 587);
    $user = trim((string) ($cfg['smtp_user'] ?? ''));
    $pass = (string) ($cfg['smtp_pass'] ?? '');
    $from = trim((string) ($cfg['smtp_from'] ?? ''));

    $siteName = (string) ($cfg['site_name'] ?? 'BSAFE');
    $siteUrl = rtrim((string) ($cfg['site_url'] ?? ''), '/');
    $bannerPath = dirname(__DIR__) . '/public/images/banner-main.png';
    $inlineAttachments = [];
    $logoBlock = '';
    if (is_file($bannerPath) && is_readable($bannerPath)) {
        $bannerData = @file_get_contents($bannerPath);
        if ($bannerData !== false) {
            $size = @getimagesize($bannerPath);
            $displayW = 320;
            $displayH = ($size && isset($size[0], $size[1]) && (int) $size[0] > 0)
                ? (int) round($displayW * (int) $size[1] / (int) $size[0])
                : 64;
            $linkStart = $siteUrl !== '' ? '<a href="' . htmlspecialchars($siteUrl) . '" style="text-decoration:none">' : '';
            $linkEnd = $siteUrl !== '' ? '</a>' : '';
            $logoBlock = '<div style="text-align:center;margin-bottom:1.5rem;padding:1rem 0">' . $linkStart . '<img src="cid:banner" alt="' . htmlspecialchars($siteName) . '" width="' . $displayW . '" height="' . $displayH . '" style="max-width:100%;height:auto;display:block;margin:0 auto;border:0">' . $linkEnd . '</div>';
            $inlineAttachments[] = ['cid' => 'banner', 'content' => $bannerData, 'content_type' => 'image/png'];
        }
    }
    if ($logoBlock === '' && $siteUrl !== '') {
        $logoUrl = $siteUrl . '/images/banner-main.png';
        $logoBlock = '<div style="text-align:center;margin-bottom:1.5rem;padding:1rem 0"><a href="' . htmlspecialchars($siteUrl) . '" style="text-decoration:none"><img src="' . htmlspecialchars($logoUrl) . '" alt="' . htmlspecialchars($siteName) . '" width="320" height="64" style="max-width:100%;height:auto;display:block;margin:0 auto"></a></div>';
    }
    $defaultSubjectMap = [
        'signup'         => $siteName . ' - Verify your email',
        'login_mfa'      => $siteName . ' - Login verification code',
        'password_reset'  => $siteName . ' - Password reset code',
        'change_email'   => $siteName . ' - Confirm your new email',
    ];
    $defaultText = "Your verification code is: {code}\n\nThis code expires in 10 minutes.\nIf you did not request this, ignore this message.";
    $legalFooterText = "\n\n---\nThis email is confidential and intended for the addressee only. If you are not the intended recipient, please delete this email immediately and do not use, copy, or disclose its contents.";
    $legalFooterHtml = '<hr style="border:none;border-top:1px solid #1f2937;margin:1.5rem 0"><p style="color:#9ca3af;font-size:.75rem;line-height:1.5">This email is confidential and intended for the addressee only. If you are not the intended recipient, please delete this email immediately and do not use, copy, or disclose its contents. Unauthorized use or disclosure may be unlawful.</p>';
    $defaultHtml = '<table role="presentation" cellpadding="0" cellspacing="0" width="100%" style="background:#0b0f19;font-family:sans-serif"><tr><td align="center" style="padding:2rem 1rem"><table role="presentation" cellpadding="0" cellspacing="0" width="100%" style="max-width:480px;background:#111827;border:1px solid #1f2937;border-radius:.75rem;padding:2rem"><tr><td style="color:#d1d5db">'
        . $logoBlock
        . '<p style="margin:0 0 1rem;color:#e5e7eb">Your verification code is:</p>'
        . '<div style="font-size:4rem;font-weight:bold;letter-spacing:.3rem;background:#1f2937;color:#f9fafb;padding:1rem;border-radius:.5rem;text-align:center;margin:1rem 0;border:1px solid #374151">{code}</div>'
        . '<p style="color:#9ca3af;font-size:.85rem;margin:0">This code expires in 10 minutes. If you did not request this, ignore this email.</p>'
        . $legalFooterHtml
        . '</td></tr></table></td></tr></table>';

    $templates = $cfg['email_templates'] ?? [];
    $t = $templates[$purpose] ?? [];
    $subject = (string) ($t['subject'] ?? $defaultSubjectMap[$purpose] ?? $siteName . ' - Verification code');
    $text = (string) ($t['body_text'] ?? $defaultText);
    $html = (string) ($t['body_html'] ?? $defaultHtml);

    $replace = ['{code}' => $code, '{site_name}' => $siteName];
    $replaceHtml = ['{code}' => htmlspecialchars($code), '{site_name}' => htmlspecialchars($siteName)];
    $subject = str_replace(array_keys($replace), array_values($replace), $subject);
    $text = str_replace(array_keys($replace), array_values($replace), $text) . $legalFooterText;
    $html = str_replace(array_keys($replaceHtml), array_values($replaceHtml), $html);
    if (strpos($html, 'confidential and intended for the addressee') === false) {
        $html .= $legalFooterHtml;
    }

    if ($host !== '' && $user !== '' && $from !== '') {
        $sent = bsafe_smtp_send($host, $port, $user, $pass, $from, $to, $subject, $text, $html, $cfg, $inlineAttachments);
        if ($sent) {
            error_log("[bsafe-email] Sent {$purpose} code to {$to}");
            return;
        }
        error_log("[bsafe-email] SMTP send failed for {$to}. Code for manual use: {$code}");
        $hint = (stripos($host, 'gmail') !== false)
            ? ' For Gmail, use an App Password (not your regular password) if 2-Step Verification is on. Create one at myaccount.google.com/apppasswords'
            : ' Check Admin > Email settings (host, port, credentials).';
        throw new RuntimeException('SMTP send failed.' . $hint);
    }

    error_log("[bsafe-email] purpose={$purpose} to={$to} code={$code}");
    throw new RuntimeException('Email not configured. Configure SMTP in Admin > Email to send verification codes.');
}

/**
 * @param list<array{filename:string, content:string, content_type:string}> $fileAttachments
 */
function bsafe_send_support_message(string $to, string $subject, string $body, string $fromEmail, string $fromName, array $cfg, array $fileAttachments = []): bool {
    $host = trim((string) ($cfg['smtp_host'] ?? ''));
    $port = (int) ($cfg['smtp_port'] ?? 587);
    $user = trim((string) ($cfg['smtp_user'] ?? ''));
    $pass = (string) ($cfg['smtp_pass'] ?? '');
    $from = trim((string) ($cfg['smtp_from'] ?? ''));
    if ($host === '' || $user === '' || $from === '') {
        error_log('[bsafe-email] Support message not sent: SMTP not configured. to=' . $to . ' subject=' . substr($subject, 0, 50));
        return false;
    }
    $subj = '[Support] ' . substr(trim($subject), 0, 100) ?: 'Message from member';
    $text = substr(trim($body), 0, 4000) . "\n\n---\nFrom: {$fromEmail}\nName: {$fromName}";
    if ($fileAttachments !== []) {
        $text .= "\n(Includes " . count($fileAttachments) . ' attachment(s).)';
    }
    $bodyEsc = htmlspecialchars(substr(trim($body), 0, 4000), ENT_QUOTES, 'UTF-8');
    $fromEsc = htmlspecialchars($fromEmail, ENT_QUOTES, 'UTF-8');
    $nameEsc = htmlspecialchars($fromName, ENT_QUOTES, 'UTF-8');
    $attNote = $fileAttachments !== [] ? '<p style="color:#6b7280;font-size:.9rem">This message includes file attachment(s).</p>' : '';
    $html = "<div style=\"font-family:sans-serif;max-width:560px;margin:0 auto;padding:2rem\"><p style=\"white-space:pre-wrap\">{$bodyEsc}</p>{$attNote}<hr><p style=\"color:#6b7280;font-size:.9rem\">From: {$fromEsc}<br>Name: {$nameEsc}</p></div>";
    return bsafe_smtp_send($host, $port, $user, $pass, $from, $to, $subj, $text, $html, $cfg, [], $fileAttachments);
}

function bsafe_send_license_expiry_email(string $to, string $licenseKey, string $planName, string $expiresAt, int $daysLeft, string $reminderType, array $cfg): bool {
    $host = trim((string) ($cfg['smtp_host'] ?? ''));
    $port = (int) ($cfg['smtp_port'] ?? 587);
    $user = trim((string) ($cfg['smtp_user'] ?? ''));
    $pass = (string) ($cfg['smtp_pass'] ?? '');
    $from = trim((string) ($cfg['smtp_from'] ?? ''));
    if ($host === '' || $user === '' || $from === '') {
        error_log('[bsafe-email] License expiry email not sent: SMTP not configured. to=' . $to);
        return false;
    }
    $siteName = (string) ($cfg['site_name'] ?? 'BSAFE');
    $siteUrl = rtrim((string) ($cfg['site_url'] ?? ''), '/');
    $accountUrl = $siteUrl !== '' ? $siteUrl . '/account' : '/account';
    $dateStr = $expiresAt !== '' ? date('F j, Y', strtotime($expiresAt)) : '';
    $messages = [
        '7d' => ['subject' => $siteName . ' - Your license expires in 1 week', 'lead' => 'Your BSAFE license expires in 7 days.', 'action' => 'Please renew soon to avoid interruption.'],
        '3d' => ['subject' => $siteName . ' - Your license expires in 3 days', 'lead' => 'Your BSAFE license expires in 3 days.', 'action' => 'Please renew to continue using BSAFE.'],
        '1d' => ['subject' => $siteName . ' - Your license expires tomorrow', 'lead' => 'Your BSAFE license expires tomorrow (' . $dateStr . ').', 'action' => 'Renew now to avoid service interruption.'],
        'expired' => ['subject' => $siteName . ' - Your license has expired', 'lead' => 'Your BSAFE license has expired.', 'action' => 'Renew your license to restore access.'],
    ];
    $m = $messages[$reminderType] ?? $messages['7d'];
    $subject = $m['subject'];
    $text = $m['lead'] . "\n\nPlan: " . $planName . "\nLicense key: " . $licenseKey . "\n" . ($dateStr !== '' ? "Expiry date: " . $dateStr . "\n" : "") . "\n" . $m['action'] . "\n\nView your account: " . $accountUrl;
    $html = '<div style="font-family:sans-serif;max-width:560px;margin:0 auto;padding:2rem">
        <h2 style="color:#f87171">' . htmlspecialchars($m['lead']) . '</h2>
        <p>Plan: <strong>' . htmlspecialchars($planName) . '</strong><br>License key: <code>' . htmlspecialchars($licenseKey) . '</code></p>'
        . ($dateStr !== '' ? '<p>Expiry date: ' . htmlspecialchars($dateStr) . '</p>' : '')
        . '<p>' . htmlspecialchars($m['action']) . '</p>
        <p><a href="' . htmlspecialchars($accountUrl) . '" style="display:inline-block;background:#2563eb;color:white;padding:.5rem 1rem;text-decoration:none;border-radius:.375rem">View your account</a></p>
        </div>';
    return bsafe_smtp_send($host, $port, $user, $pass, $from, $to, $subject, $text, $html, $cfg);
}

function bsafe_send_license_created_email(string $to, string $licenseKey, string $planName, int $seats, string $expiresAt, string $resetCode, string $resetUrl, array $cfg): bool {
    $host = trim((string) ($cfg['smtp_host'] ?? ''));
    $port = (int) ($cfg['smtp_port'] ?? 587);
    $user = trim((string) ($cfg['smtp_user'] ?? ''));
    $pass = (string) ($cfg['smtp_pass'] ?? '');
    $from = trim((string) ($cfg['smtp_from'] ?? ''));
    if ($host === '' || $user === '' || $from === '') {
        error_log('[bsafe-email] License created email not sent: SMTP not configured. to=' . $to);
        return false;
    }
    $siteName = (string) ($cfg['site_name'] ?? 'BSAFE');
    $siteUrl = rtrim((string) ($cfg['site_url'] ?? ''), '/');
    $dateStr = $expiresAt !== '' ? date('F j, Y', strtotime($expiresAt)) : 'Never';
    $subject = $siteName . ' - Your BSAFE account and license';
    $text = "You now have an account at " . $siteName . ".\n\n"
        . "License details:\n"
        . "Plan: " . $planName . "\n"
        . "License key: " . $licenseKey . "\n"
        . "Seats: " . $seats . "\n"
        . "Expires: " . $dateStr . "\n\n"
        . "Your one-time verification code: " . $resetCode . "\n\n"
        . "Set your password at: " . $resetUrl . "\n"
        . "Enter the code above, then choose your new password.\n\n"
        . "Sign in at " . ($siteUrl !== '' ? $siteUrl . '/login' : '/login');
    $bannerPath = dirname(__DIR__) . '/public/images/banner-main.png';
    $inlineAttachments = [];
    $logoBlock = '';
    if (is_file($bannerPath) && is_readable($bannerPath)) {
        $bannerData = @file_get_contents($bannerPath);
        if ($bannerData !== false) {
            $size = @getimagesize($bannerPath);
            $displayW = 320;
            $displayH = ($size && isset($size[0], $size[1]) && (int) $size[0] > 0)
                ? (int) round($displayW * (int) $size[1] / (int) $size[0])
                : 64;
            $linkStart = $siteUrl !== '' ? '<a href="' . htmlspecialchars($siteUrl) . '" style="text-decoration:none">' : '';
            $linkEnd = $siteUrl !== '' ? '</a>' : '';
            $logoBlock = '<div style="text-align:center;margin-bottom:1.5rem;padding:1rem 0">' . $linkStart . '<img src="cid:banner" alt="' . htmlspecialchars($siteName) . '" width="' . $displayW . '" height="' . $displayH . '" style="max-width:100%;height:auto;display:block;margin:0 auto;border:0">' . $linkEnd . '</div>';
            $inlineAttachments[] = ['cid' => 'banner', 'content' => $bannerData, 'content_type' => 'image/png'];
        }
    }
    if ($logoBlock === '' && $siteUrl !== '') {
        $logoUrl = $siteUrl . '/images/banner-main.png';
        $logoBlock = '<div style="text-align:center;margin-bottom:1.5rem;padding:1rem 0"><a href="' . htmlspecialchars($siteUrl) . '" style="text-decoration:none"><img src="' . htmlspecialchars($logoUrl) . '" alt="' . htmlspecialchars($siteName) . '" width="320" height="64" style="max-width:100%;height:auto;display:block;margin:0 auto"></a></div>';
    }
    $legalFooterHtml = '<hr style="border:none;border-top:1px solid #1f2937;margin:1.5rem 0"><p style="color:#9ca3af;font-size:.75rem;line-height:1.5">This email is confidential and intended for the addressee only. If you are not the intended recipient, please delete this email immediately and do not use, copy, or disclose its contents. Unauthorized use or disclosure may be unlawful.</p>';
    $html = '<table role="presentation" cellpadding="0" cellspacing="0" width="100%" style="background:#0b0f19;font-family:sans-serif"><tr><td align="center" style="padding:2rem 1rem"><table role="presentation" cellpadding="0" cellspacing="0" width="100%" style="max-width:480px;background:#111827;border:1px solid #1f2937;border-radius:.75rem;padding:2rem"><tr><td style="color:#d1d5db">'
        . $logoBlock
        . '<p style="margin:0 0 1rem;color:#e5e7eb">Welcome to ' . htmlspecialchars($siteName) . '. You now have an account with the following license:</p>'
        . '<table style="border-collapse:collapse;font-size:.9rem;margin:1rem 0;width:100%"><tr><td style="padding:.25rem .5rem 0 0;color:#9ca3af"><strong>Plan</strong></td><td>' . htmlspecialchars($planName) . '</td></tr><tr><td style="padding:.25rem .5rem 0 0;color:#9ca3af"><strong>License key</strong></td><td><code style="background:#1f2937;padding:.2rem .4rem;border-radius:.25rem">' . htmlspecialchars($licenseKey) . '</code></td></tr><tr><td style="padding:.25rem .5rem 0 0;color:#9ca3af"><strong>Seats</strong></td><td>' . $seats . '</td></tr><tr><td style="padding:.25rem .5rem 0 0;color:#9ca3af"><strong>Expires</strong></td><td>' . htmlspecialchars($dateStr) . '</td></tr></table>'
        . '<p style="margin:1rem 0 .5rem;color:#e5e7eb">Your one-time verification code:</p>'
        . '<div style="font-size:4rem;font-weight:bold;letter-spacing:.3rem;background:#1f2937;color:#f9fafb;padding:1rem;border-radius:.5rem;text-align:center;margin:1rem 0;border:1px solid #374151">' . htmlspecialchars($resetCode) . '</div>'
        . '<p style="color:#9ca3af;font-size:.85rem;margin:0">Enter this code at the link below to set your password. Expires in 15 minutes.</p>'
        . '<p style="margin:1rem 0"><a href="' . htmlspecialchars($resetUrl) . '" style="display:inline-block;background:#2563eb;color:white;padding:.5rem 1rem;text-decoration:none;border-radius:.375rem">Set your password</a></p>'
        . '<p style="color:#9ca3af;font-size:.85rem;margin:0"><a href="' . htmlspecialchars($siteUrl !== '' ? $siteUrl . '/login' : '/login') . '" style="color:#7aa2f7">Sign in</a> after setting your password.</p>'
        . $legalFooterHtml
        . '</td></tr></table></td></tr></table>';
    $sent = bsafe_smtp_send($host, $port, $user, $pass, $from, $to, $subject, $text, $html, $cfg, $inlineAttachments);
    if (!$sent) {
        error_log('[bsafe-email] License created email SMTP send failed. to=' . $to . ' Check PHP error log above for AUTH or DATA error.');
    }
    return $sent;
}

function bsafe_send_activity_alert(string $to, array $payload, array $cfg): bool {
    $host = trim((string) ($cfg['smtp_host'] ?? ''));
    $port = (int) ($cfg['smtp_port'] ?? 587);
    $user = trim((string) ($cfg['smtp_user'] ?? ''));
    $pass = (string) ($cfg['smtp_pass'] ?? '');
    $from = trim((string) ($cfg['smtp_from'] ?? ''));
    if ($host === '' || $user === '' || $from === '') {
        error_log('[bsafe-email] Activity alert not sent: SMTP not configured. to=' . $to);
        return false;
    }
    $attacks = (int) ($payload['attacks'] ?? 0);
    $errors = (int) ($payload['errors'] ?? 0);
    $requests = (int) ($payload['requests'] ?? 0);
    $downloads = (int) ($payload['downloads'] ?? 0);
    $period = (string) ($payload['period'] ?? 'last hour');
    $subject = 'BSAFE - Activity alert: ' . $attacks . ' attacks, ' . $errors . ' errors in last hour';
    $text = "BSAFE licensing server activity alert.\n\nPeriod: {$period}\nRequests: {$requests}\nAttacks: {$attacks}\nErrors: {$errors}\nDownloads: {$downloads}\n\nCheck the Admin > Logs tab for details.";
    $html = '<div style="font-family:sans-serif;max-width:560px;margin:0 auto;padding:2rem">
        <h2 style="color:#f87171">BSAFE Activity Alert</h2>
        <p>Unusual activity detected on your licensing server.</p>
        <table style="border-collapse:collapse;font-size:.9rem">
        <tr><td style="padding:.25rem .5rem 0 0"><strong>Period</strong></td><td>' . htmlspecialchars($period) . '</td></tr>
        <tr><td style="padding:.25rem .5rem 0 0"><strong>Requests</strong></td><td>' . $requests . '</td></tr>
        <tr><td style="padding:.25rem .5rem 0 0;color:#f87171"><strong>Attacks</strong></td><td>' . $attacks . '</td></tr>
        <tr><td style="padding:.25rem .5rem 0 0;color:#fbbf24"><strong>Errors</strong></td><td>' . $errors . '</td></tr>
        <tr><td style="padding:.25rem .5rem 0 0"><strong>Downloads</strong></td><td>' . $downloads . '</td></tr>
        </table>
        <p style="color:#6b7280;font-size:.9rem;margin-top:1rem">Check the Admin > Logs tab for details.</p>
        </div>';
    return bsafe_smtp_send($host, $port, $user, $pass, $from, $to, $subject, $text, $html, $cfg);
}

/**
 * @param list<array{cid?:string, content:string, content_type?:string}> $inlineAttachments
 * @param list<array{filename:string, content:string, content_type:string}> $fileAttachments
 */
function bsafe_smtp_send(string $host, int $port, string $user, string $pass, string $from, string $to, string $subject, string $text, string $html, array $cfg = [], array $inlineAttachments = [], array $fileAttachments = []): bool {
    // Defense in depth: every entry into the SMTP layer rescrubs From / To /
    // Subject so a bad caller (or a stale row in site_settings written before
    // the header sanitizer landed) still cannot inject CR/LF and forge an
    // extra header. Body/text/html intentionally allow newlines.
    $from = bsafe_email_header_sanitize($from, 320);
    $to = bsafe_email_header_sanitize($to, 320);
    $subject = bsafe_email_header_sanitize($subject, 200);
    if (bsafe_curl_smtp_available()) {
        $ok = bsafe_smtp_send_curl($host, $port, $user, $pass, $from, $to, $subject, $text, $html, $cfg, $inlineAttachments, $fileAttachments);
        if ($ok) {
            return true;
        }
        error_log('[bsafe-email] cURL SMTP send failed, falling back to socket SMTP');
    }
    return bsafe_smtp_send_socket($host, $port, $user, $pass, $from, $to, $subject, $text, $html, $cfg, $inlineAttachments, $fileAttachments);
}

function bsafe_smtp_send_socket(string $host, int $port, string $user, string $pass, string $from, string $to, string $subject, string $text, string $html, array $cfg = [], array $inlineAttachments = [], array $fileAttachments = []): bool {
    $from = bsafe_email_header_sanitize($from, 320);
    $to = bsafe_email_header_sanitize($to, 320);
    $subject = bsafe_email_header_sanitize($subject, 200);
    $encryption = $cfg['smtp_encryption'] ?? 'starttls';
    if (!in_array($encryption, ['starttls', 'ssl', 'none'], true)) $encryption = 'starttls';
    $useSslFromStart = ($encryption === 'ssl');
    $useStarttls = ($encryption === 'starttls');
    $addr = ($useSslFromStart ? 'ssl://' : '') . $host . ':' . $port;
    $errno = 0;
    $errstr = '';
    $verify = ($cfg['smtp_ssl_verify'] ?? true) !== false;
    $sslOpts = $verify ? ['verify_peer' => true, 'verify_peer_name' => true] : ['verify_peer' => false, 'verify_peer_name' => false];
    $ctx = stream_context_create(['ssl' => $sslOpts]);
    $sock = @stream_socket_client($addr, $errno, $errstr, 15, STREAM_CLIENT_CONNECT, $ctx);
    if (!$sock) {
        error_log('[bsafe-email] SMTP connect failed: ' . $addr . ' errno=' . $errno . ' ' . $errstr);
        return false;
    }
    stream_set_timeout($sock, 15);

    $read = function () use ($sock): string {
        $r = @fgets($sock, 1024);
        return $r !== false ? $r : '';
    };
    $write = function (string $s) use ($sock): void {
        @fwrite($sock, $s . "\r\n");
    };

    $read();
    $write('EHLO ' . ($_SERVER['SERVER_NAME'] ?? 'localhost'));
    while ($line = $read()) {
        if (substr($line, 3, 1) === ' ') break;
    }
    if ($useStarttls && !$useSslFromStart) {
        $write('STARTTLS');
        $read();
        stream_socket_enable_crypto($sock, true, STREAM_CRYPTO_METHOD_TLS_CLIENT);
        $write('EHLO ' . ($_SERVER['SERVER_NAME'] ?? 'localhost'));
        while ($line = $read()) {
            if (substr($line, 3, 1) === ' ') break;
        }
    }
    $write('AUTH LOGIN');
    $read();
    $write(base64_encode($user));
    $read();
    $write(base64_encode($pass));
    $authResp = $read();
    if (strpos($authResp, '235') === false) {
        error_log('[bsafe-email] SMTP AUTH failed: ' . trim($authResp));
        fclose($sock);
        return false;
    }
    $write('MAIL FROM:<' . $from . '>');
    $read();
    $write('RCPT TO:<' . $to . '>');
    $read();
    $write('DATA');
    $read();
    $boundaryAlt = 'bsafe_' . bin2hex(random_bytes(8));
    $boundaryRel = 'bsafe_r_' . bin2hex(random_bytes(8));
    if (count($fileAttachments) > 0) {
        $boundaryMixed = 'bsafe_m_' . bin2hex(random_bytes(8));
        $inner = "--{$boundaryAlt}\r\nContent-Type: text/plain; charset=utf-8\r\n\r\n{$text}\r\n"
            . "--{$boundaryAlt}\r\nContent-Type: text/html; charset=utf-8\r\n\r\n{$html}\r\n"
            . "--{$boundaryAlt}--\r\n";
        $mixed = "--{$boundaryMixed}\r\nContent-Type: multipart/alternative; boundary=\"{$boundaryAlt}\"\r\n\r\n{$inner}";
        foreach ($fileAttachments as $fa) {
            $fn = str_replace(["\r", "\n", '"'], '', (string) ($fa['filename'] ?? 'file.bin'));
            $fn = substr($fn, 0, 180);
            $ct = preg_replace('/[^a-z0-9\/+.-]+/i', '', (string) ($fa['content_type'] ?? 'application/octet-stream'));
            if ($ct === '') {
                $ct = 'application/octet-stream';
            }
            $b64 = chunk_split(base64_encode($fa['content']));
            $mixed .= "--{$boundaryMixed}\r\nContent-Type: {$ct}\r\nContent-Transfer-Encoding: base64\r\nContent-Disposition: attachment; filename=\"{$fn}\"\r\n\r\n{$b64}\r\n";
        }
        $mixed .= "--{$boundaryMixed}--\r\n";
        $body = "From: {$from}\r\nTo: {$to}\r\nSubject: {$subject}\r\nMIME-Version: 1.0\r\n"
            . "Content-Type: multipart/mixed; boundary=\"{$boundaryMixed}\"\r\n\r\n{$mixed}.\r\n";
    } elseif (count($inlineAttachments) > 0) {
        $related = "--{$boundaryRel}\r\nContent-Type: text/html; charset=utf-8\r\n\r\n{$html}\r\n";
        foreach ($inlineAttachments as $att) {
            $cid = $att['cid'] ?? 'banner';
            $ct = $att['content_type'] ?? 'image/png';
            $related .= "--{$boundaryRel}\r\nContent-Type: {$ct}\r\nContent-Transfer-Encoding: base64\r\nContent-ID: <{$cid}>\r\nContent-Disposition: inline; filename=\"banner.png\"\r\n\r\n";
            $related .= chunk_split(base64_encode($att['content'])) . "\r\n";
        }
        $related .= "--{$boundaryRel}--\r\n";
        $body = "From: {$from}\r\nTo: {$to}\r\nSubject: {$subject}\r\nMIME-Version: 1.0\r\n"
            . "Content-Type: multipart/alternative; boundary=\"{$boundaryAlt}\"\r\n\r\n"
            . "--{$boundaryAlt}\r\nContent-Type: text/plain; charset=utf-8\r\n\r\n{$text}\r\n"
            . "--{$boundaryAlt}\r\nContent-Type: multipart/related; boundary=\"{$boundaryRel}\"\r\n\r\n{$related}"
            . "--{$boundaryAlt}--\r\n.\r\n";
    } else {
        $body = "From: {$from}\r\nTo: {$to}\r\nSubject: {$subject}\r\nMIME-Version: 1.0\r\n"
            . "Content-Type: multipart/alternative; boundary=\"{$boundaryAlt}\"\r\n\r\n"
            . "--{$boundaryAlt}\r\nContent-Type: text/plain; charset=utf-8\r\n\r\n{$text}\r\n"
            . "--{$boundaryAlt}\r\nContent-Type: text/html; charset=utf-8\r\n\r\n{$html}\r\n"
            . "--{$boundaryAlt}--\r\n.\r\n";
    }
    $write($body);
    $dataResp = '';
    while (($line = $read()) !== '') {
        $dataResp .= $line;
        if (strlen($line) >= 4 && ($line[3] === ' ' || $line[3] === "\t")) {
            break;
        }
    }
    fclose($sock);
    if (strpos($dataResp, '250') === false) {
        error_log('[bsafe-email] SMTP DATA failed: ' . trim($dataResp));
        return false;
    }
    return true;
}

function bsafe_smtp_send_curl(string $host, int $port, string $user, string $pass, string $from, string $to, string $subject, string $text, string $html, array $cfg = [], array $inlineAttachments = [], array $fileAttachments = []): bool {
    if (!bsafe_curl_smtp_available()) {
        return false;
    }
    $from = bsafe_email_header_sanitize($from, 320);
    $to = bsafe_email_header_sanitize($to, 320);
    $subject = bsafe_email_header_sanitize($subject, 200);
    $encryption = $cfg['smtp_encryption'] ?? 'starttls';
    if (!in_array($encryption, ['starttls', 'ssl', 'none'], true)) $encryption = 'starttls';
    $verify = ($cfg['smtp_ssl_verify'] ?? true) !== false;
    $scheme = ($encryption === 'ssl') ? 'smtps' : 'smtp';
    $smtpUrl = $scheme . '://' . $host . ':' . $port;

    $boundaryAlt = 'bsafe_' . bin2hex(random_bytes(8));
    $boundaryRel = 'bsafe_r_' . bin2hex(random_bytes(8));
    if (count($fileAttachments) > 0) {
        $boundaryMixed = 'bsafe_m_' . bin2hex(random_bytes(8));
        $inner = "--{$boundaryAlt}\r\nContent-Type: text/plain; charset=utf-8\r\n\r\n{$text}\r\n"
            . "--{$boundaryAlt}\r\nContent-Type: text/html; charset=utf-8\r\n\r\n{$html}\r\n"
            . "--{$boundaryAlt}--\r\n";
        $mixed = "--{$boundaryMixed}\r\nContent-Type: multipart/alternative; boundary=\"{$boundaryAlt}\"\r\n\r\n{$inner}";
        foreach ($fileAttachments as $fa) {
            $fn = str_replace(["\r", "\n", '"'], '', (string) ($fa['filename'] ?? 'file.bin'));
            $fn = substr($fn, 0, 180);
            $ct = preg_replace('/[^a-z0-9\/+.-]+/i', '', (string) ($fa['content_type'] ?? 'application/octet-stream'));
            if ($ct === '') {
                $ct = 'application/octet-stream';
            }
            $b64 = chunk_split(base64_encode($fa['content']));
            $mixed .= "--{$boundaryMixed}\r\nContent-Type: {$ct}\r\nContent-Transfer-Encoding: base64\r\nContent-Disposition: attachment; filename=\"{$fn}\"\r\n\r\n{$b64}\r\n";
        }
        $mixed .= "--{$boundaryMixed}--\r\n";
        $payload = "From: {$from}\r\nTo: {$to}\r\nSubject: {$subject}\r\nMIME-Version: 1.0\r\n"
            . "Content-Type: multipart/mixed; boundary=\"{$boundaryMixed}\"\r\n\r\n{$mixed}";
    } elseif (count($inlineAttachments) > 0) {
        $related = "--{$boundaryRel}\r\nContent-Type: text/html; charset=utf-8\r\n\r\n{$html}\r\n";
        foreach ($inlineAttachments as $att) {
            $cid = $att['cid'] ?? 'banner';
            $ct = $att['content_type'] ?? 'image/png';
            $related .= "--{$boundaryRel}\r\nContent-Type: {$ct}\r\nContent-Transfer-Encoding: base64\r\nContent-ID: <{$cid}>\r\nContent-Disposition: inline; filename=\"banner.png\"\r\n\r\n";
            $related .= chunk_split(base64_encode($att['content'])) . "\r\n";
        }
        $related .= "--{$boundaryRel}--\r\n";
        $payload = "From: {$from}\r\nTo: {$to}\r\nSubject: {$subject}\r\nMIME-Version: 1.0\r\n"
            . "Content-Type: multipart/alternative; boundary=\"{$boundaryAlt}\"\r\n\r\n"
            . "--{$boundaryAlt}\r\nContent-Type: text/plain; charset=utf-8\r\n\r\n{$text}\r\n"
            . "--{$boundaryAlt}\r\nContent-Type: multipart/related; boundary=\"{$boundaryRel}\"\r\n\r\n{$related}"
            . "--{$boundaryAlt}--\r\n";
    } else {
        $payload = "From: {$from}\r\nTo: {$to}\r\nSubject: {$subject}\r\nMIME-Version: 1.0\r\n"
            . "Content-Type: multipart/alternative; boundary=\"{$boundaryAlt}\"\r\n\r\n"
            . "--{$boundaryAlt}\r\nContent-Type: text/plain; charset=utf-8\r\n\r\n{$text}\r\n"
            . "--{$boundaryAlt}\r\nContent-Type: text/html; charset=utf-8\r\n\r\n{$html}\r\n"
            . "--{$boundaryAlt}--\r\n";
    }
    $payloadLen = strlen($payload);
    $payloadPos = 0;
    $readFn = function ($ch, $fd, $length) use (&$payload, &$payloadPos, $payloadLen) {
        if ($payloadPos >= $payloadLen) return '';
        $chunk = substr($payload, $payloadPos, $length);
        $payloadPos += strlen($chunk);
        return $chunk;
    };

    $ch = curl_init();
    if ($ch === false) return false;
    $rcpts = curl_slist_append(null, '<' . $to . '>');
    if ($rcpts === false) {
        curl_close($ch);
        error_log('[bsafe-email] cURL SMTP failed: curl_slist_append returned false');
        return false;
    }
    curl_setopt($ch, CURLOPT_URL, $smtpUrl);
    curl_setopt($ch, CURLOPT_USERNAME, $user);
    curl_setopt($ch, CURLOPT_PASSWORD, $pass);
    curl_setopt($ch, CURLOPT_MAIL_FROM, '<' . $from . '>');
    curl_setopt($ch, CURLOPT_MAIL_RCPT, $rcpts);
    curl_setopt($ch, CURLOPT_UPLOAD, true);
    curl_setopt($ch, CURLOPT_READFUNCTION, $readFn);
    curl_setopt($ch, CURLOPT_CONNECTTIMEOUT, 10);
    curl_setopt($ch, CURLOPT_TIMEOUT, 25);
    curl_setopt($ch, CURLOPT_SSL_VERIFYPEER, $verify);
    curl_setopt($ch, CURLOPT_SSL_VERIFYHOST, $verify ? 2 : 0);
    if ($encryption === 'starttls') {
        curl_setopt($ch, CURLOPT_USE_SSL, CURLUSESSL_ALL);
    } elseif ($encryption === 'ssl') {
        curl_setopt($ch, CURLOPT_USE_SSL, CURLUSESSL_ALL);
    } else {
        curl_setopt($ch, CURLOPT_USE_SSL, CURLUSESSL_NONE);
    }
    curl_setopt($ch, CURLOPT_VERBOSE, false);
    $ok = curl_exec($ch);
    $err = $ok ? '' : curl_error($ch);
    $code = (int) curl_getinfo($ch, CURLINFO_RESPONSE_CODE);
    curl_slist_free_all($rcpts);
    curl_close($ch);
    if ($ok) return true;
    error_log('[bsafe-email] cURL SMTP error: ' . $err . ' code=' . $code);
    return false;
}

/**
 * Test SMTP connection and authentication. Does not send email.
 * Returns ['ok' => bool, 'message' => string].
 */
function bsafe_smtp_test_connection(string $host, int $port, string $encryption, string $user, string $pass, string $from, array $cfg = []): array {
    if (bsafe_curl_smtp_available()) {
        $probe = bsafe_smtp_test_connection_curl($host, $port, $encryption, $user, $pass, $from, $cfg);
        if ($probe['ok'] || empty($probe['fallback'])) {
            return $probe;
        }
        error_log('[bsafe-email] cURL SMTP probe failed, trying socket fallback: ' . ($probe['message'] ?? 'unknown'));
    }

    $account = $user !== '' ? $user : $from;
    if (trim($host) === '') {
        return ['ok' => false, 'message' => 'SMTP host is required.'];
    }
    if (trim($user) === '' || trim($from) === '') {
        return ['ok' => false, 'message' => 'Username and From address are required.'];
    }
    if ($pass === '') {
        return ['ok' => false, 'message' => 'Password is required to test. Enter the password and try again.'];
    }

    $deadline = time() + 18;
    $timeout = 8;
    $useSslFromStart = ($encryption === 'ssl');
    $useStarttls = ($encryption === 'starttls');
    $sslOpts = ['verify_peer' => false, 'verify_peer_name' => false, 'allow_self_signed' => true];
    $ctx = stream_context_create(['ssl' => $sslOpts]);
    @ini_set('default_socket_timeout', (string) $timeout);

    $addr = ($useSslFromStart ? 'ssl://' : 'tcp://') . $host . ':' . $port;
    $errno = 0;
    $errstr = '';
    $sock = @stream_socket_client($addr, $errno, $errstr, $timeout, STREAM_CLIENT_CONNECT, $ctx);
    if (!$sock) {
        $hint = $errstr !== '' ? ': ' . $errstr : '';
        return ['ok' => false, 'message' => 'Could not connect to ' . $host . ':' . $port . $hint . ' Check host, port, and firewall. Port 587 may be blocked.'];
    }
    stream_set_timeout($sock, 6);

    $read = function () use ($sock, &$deadline): string {
        if (time() >= $deadline) return '';
        $r = @fgets($sock, 1024);
        return $r !== false ? $r : '';
    };
    $write = function (string $s) use ($sock): void {
        @fwrite($sock, $s . "\r\n");
    };
    $readMultiline = function () use ($read): string {
        $last = '';
        $maxLines = 50;
        while (($line = $read()) && --$maxLines > 0) {
            $last = $line;
            if (strlen($line) >= 4 && $line[3] === ' ') break;
        }
        return $last;
    };

    $banner = $read();
    if ($banner === '') {
        fclose($sock);
        return ['ok' => false, 'message' => 'No response from ' . $host . ':' . $port . '. Server may be unreachable or slow.'];
    }

    $write('EHLO ' . ($_SERVER['SERVER_NAME'] ?? 'localhost'));
    $readMultiline();

    if ($useStarttls && !$useSslFromStart) {
        $write('STARTTLS');
        $starttlsResp = $read();
        $code = substr(trim($starttlsResp), 0, 1);
        if ($code === '5' || $code === '4') {
            fclose($sock);
            return ['ok' => false, 'message' => 'Server did not accept STARTTLS. Try SSL/TLS (port 465) or check encryption setting.'];
        }
        if ($starttlsResp === '') {
            fclose($sock);
            return ['ok' => false, 'message' => 'No response to STARTTLS. Connection may have timed out.'];
        }
        $cryptoMethod = STREAM_CRYPTO_METHOD_TLSv1_2_CLIENT;
        if (defined('STREAM_CRYPTO_METHOD_TLSv1_3_CLIENT')) {
            $cryptoMethod |= STREAM_CRYPTO_METHOD_TLSv1_3_CLIENT;
        }
        $cryptoOk = @stream_socket_enable_crypto($sock, true, $cryptoMethod);
        if (!$cryptoOk) {
            fclose($sock);
            $err = error_get_last();
            $detail = $err ? (' (' . $err['message'] . ')') : '';
            return ['ok' => false, 'message' => 'TLS handshake failed' . $detail . '. Check that the server supports TLS 1.2+.'];
        }
        $write('EHLO ' . ($_SERVER['SERVER_NAME'] ?? 'localhost'));
        $readMultiline();
    }

    if (time() >= $deadline) {
        fclose($sock);
        return ['ok' => false, 'message' => 'Connection timed out during SMTP negotiation.'];
    }

    $write('AUTH LOGIN');
    $read();
    $write(base64_encode($user));
    $read();
    $write(base64_encode($pass));
    $authResp = $read();
    fclose($sock);

    if ($authResp === '') {
        return ['ok' => false, 'message' => 'No response after authentication. Connection may have timed out or been rejected.'];
    }
    if (strpos($authResp, '235') !== false) {
        return ['ok' => true, 'message' => 'Successful connection for account ' . $account . '.'];
    }
    $code = substr($authResp, 0, 3);
    if ($code === '535' || strpos($authResp, '535') !== false) {
        return ['ok' => false, 'message' => 'Authentication failed for account ' . $account . '. Check username and password. For Gmail use an App Password.'];
    }
    if ($code === '530' || strpos($authResp, '530') !== false) {
        return ['ok' => false, 'message' => 'Authentication required. Server may not allow this connection.'];
    }
    return ['ok' => false, 'message' => 'Unexpected response from server: ' . trim($authResp)];
}

function bsafe_smtp_test_connection_curl(string $host, int $port, string $encryption, string $user, string $pass, string $from, array $cfg = []): array {
    if (!bsafe_curl_smtp_available()) {
        return ['ok' => false, 'message' => 'cURL SMTP functions are not fully available on this server.', 'fallback' => true];
    }
    if (trim($host) === '') return ['ok' => false, 'message' => 'SMTP host is required.', 'fallback' => false];
    if (trim($user) === '' || trim($from) === '') return ['ok' => false, 'message' => 'Username and From address are required.', 'fallback' => false];
    if ($pass === '') return ['ok' => false, 'message' => 'Password is required to test. Enter the password and try again.', 'fallback' => false];

    if (!in_array($encryption, ['starttls', 'ssl', 'none'], true)) $encryption = 'starttls';
    $verify = ($cfg['smtp_ssl_verify'] ?? true) !== false;
    $scheme = ($encryption === 'ssl') ? 'smtps' : 'smtp';
    $smtpUrl = $scheme . '://' . $host . ':' . $port;

    $payload = "From: {$from}\r\nTo: {$from}\r\nSubject: BSAFE SMTP probe\r\n\r\nSMTP probe message.\r\n";
    $payloadLen = strlen($payload);
    $payloadPos = 0;
    $readFn = function ($ch, $fd, $length) use (&$payload, &$payloadPos, $payloadLen) {
        if ($payloadPos >= $payloadLen) return '';
        $chunk = substr($payload, $payloadPos, $length);
        $payloadPos += strlen($chunk);
        return $chunk;
    };

    $ch = curl_init();
    if ($ch === false) return ['ok' => false, 'message' => 'cURL is unavailable for SMTP test.', 'fallback' => true];
    $rcpts = curl_slist_append(null, '<' . $from . '>');
    if ($rcpts === false) {
        curl_close($ch);
        return ['ok' => false, 'message' => 'cURL SMTP recipient list setup failed.', 'fallback' => true];
    }
    curl_setopt($ch, CURLOPT_URL, $smtpUrl);
    curl_setopt($ch, CURLOPT_USERNAME, $user);
    curl_setopt($ch, CURLOPT_PASSWORD, $pass);
    curl_setopt($ch, CURLOPT_MAIL_FROM, '<' . $from . '>');
    curl_setopt($ch, CURLOPT_MAIL_RCPT, $rcpts);
    curl_setopt($ch, CURLOPT_UPLOAD, true);
    curl_setopt($ch, CURLOPT_READFUNCTION, $readFn);
    curl_setopt($ch, CURLOPT_CONNECTTIMEOUT, 10);
    curl_setopt($ch, CURLOPT_TIMEOUT, 20);
    curl_setopt($ch, CURLOPT_SSL_VERIFYPEER, $verify);
    curl_setopt($ch, CURLOPT_SSL_VERIFYHOST, $verify ? 2 : 0);
    if ($encryption === 'starttls') {
        curl_setopt($ch, CURLOPT_USE_SSL, CURLUSESSL_ALL);
    } elseif ($encryption === 'ssl') {
        curl_setopt($ch, CURLOPT_USE_SSL, CURLUSESSL_ALL);
    } else {
        curl_setopt($ch, CURLOPT_USE_SSL, CURLUSESSL_NONE);
    }
    curl_setopt($ch, CURLOPT_VERBOSE, false);
    $ok = curl_exec($ch);
    $err = $ok ? '' : trim((string) curl_error($ch));
    $code = (int) curl_getinfo($ch, CURLINFO_RESPONSE_CODE);
    curl_slist_free_all($rcpts);
    curl_close($ch);
    if ($ok) {
        return ['ok' => true, 'message' => 'Successful SMTP authentication and send test for account ' . ($user !== '' ? $user : $from) . '.'];
    }

    $msg = 'SMTP test failed.';
    $errLc = strtolower($err);
    if (strpos($errLc, 'timed out') !== false) {
        $msg = 'Connection timed out to ' . $host . ':' . $port . '. Port may be blocked by firewall.';
    } elseif (strpos($errLc, 'authentication') !== false || strpos($errLc, 'login denied') !== false || strpos($errLc, '535') !== false) {
        $msg = 'Authentication failed. Check username/password. For Gmail use an App Password.';
    } elseif ($err !== '') {
        $msg = 'SMTP error: ' . $err;
    }
    return ['ok' => false, 'message' => $msg, 'fallback' => false, 'code' => $code];
}
