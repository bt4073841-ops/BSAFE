<?php
/**
 * Email canonicalisation helpers used to enforce "one trial per email"
 * and similar per-email caps in a way that resists the trivial bypasses
 * mentioned in the audit (gmail dot insertion, +tag suffixes, capital
 * letters).
 *
 * Audit W7.4: previously bsafe_api_create_checkout treated the trim+
 * lowercase email as the trial cap key. That meant the same address
 * "user@gmail.com" could be reused as "user+1@gmail.com",
 * "user+anything@gmail.com", "u.s.e.r@gmail.com", "User@Gmail.com" and
 * each was treated as a fresh trial. That is one trial per textual
 * email, not one trial per actual recipient.
 *
 * Two helpers:
 *
 *   bsafe_canonical_email_for_cap($email)
 *       - lowercases and trims;
 *       - strips +tag from the local part for ALL providers (this is a
 *         widely-supported convention; if a provider's "+" is literal we
 *         conservatively over-merge a tiny number of mailboxes, which
 *         hurts only the cap, never deliverability);
 *       - for gmail.com / googlemail.com, also strips dots from the
 *         local part and normalises googlemail.com -> gmail.com (Google
 *         routes both to the same mailbox).
 *
 *   bsafe_email_looks_disposable($email, ?array $blocklist)
 *       - true iff the canonical domain is in $blocklist (or the small
 *         built-in starter list when $blocklist is null). Callers can
 *         decide whether to refuse trials from those domains.
 *
 * NOT used for delivery: bsafe_canonical_email_for_cap() is only the
 * key for "have we already given a free thing to this person". The
 * original textual address is still what we email, what we display,
 * and what we put on the user's profile.
 */

declare(strict_types=1);

/**
 * Canonical key for "is this the same person?" caps.
 * Returns the canonicalised lowercase form, or '' if input is unusable.
 */
function bsafe_canonical_email_for_cap(string $email): string
{
    $e = strtolower(trim($email));
    if ($e === '') return '';
    $at = strrpos($e, '@');
    if ($at === false || $at === 0 || $at === strlen($e) - 1) return $e;
    $local = substr($e, 0, $at);
    $domain = substr($e, $at + 1);

    // Strip +tag from the local part for every provider. RFC 5233 calls
    // this "subaddressing" and basically every major mail host treats it
    // as routing to the same mailbox.
    $plusPos = strpos($local, '+');
    if ($plusPos !== false) {
        $local = substr($local, 0, $plusPos);
    }

    // Gmail-specific normalisation: dots in the local part are ignored,
    // and googlemail.com is just an alias for gmail.com.
    if ($domain === 'googlemail.com') {
        $domain = 'gmail.com';
    }
    if ($domain === 'gmail.com') {
        $local = str_replace('.', '', $local);
    }

    if ($local === '') return $e;
    return $local . '@' . $domain;
}

/**
 * Optional disposable-domain check. Pass a blocklist (just the domain
 * portion, lowercase) or null to use the small built-in seed list.
 * Returns true when the canonicalised domain matches an entry.
 */
function bsafe_email_looks_disposable(string $email, ?array $blocklist = null): bool
{
    $canon = bsafe_canonical_email_for_cap($email);
    if ($canon === '') return false;
    $at = strrpos($canon, '@');
    if ($at === false) return false;
    $domain = substr($canon, $at + 1);
    if ($domain === '') return false;

    if ($blocklist === null) {
        // Tiny conservative seed. Operators should layer a real list on
        // top of this via their own config if they care.
        $blocklist = [
            'mailinator.com', 'guerrillamail.com', '10minutemail.com',
            'tempmail.com', 'temp-mail.org', 'yopmail.com', 'trashmail.com',
            'sharklasers.com', 'maildrop.cc', 'getnada.com',
        ];
    }
    return in_array($domain, $blocklist, true);
}
