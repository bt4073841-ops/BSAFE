<?php
/**
 * BSAFE Licensing storage abstraction.
 * Implement this interface for JSON files, SQLite, MySQL, PostgreSQL, MongoDB, etc.
 * API and admin code depend only on this interface; swap backends via config.
 */
declare(strict_types=1);

interface LicensingStorageInterface {
    // Auth / users
    public function findUserByEmail(string $email): ?array;
    public function findUserById(string $userId): ?array;
    public function getAccountOverview(string $userId): ?array;
    public function getUserMfaEnabled(string $userId): bool;
    public function setUserMfaEnabled(string $userId, bool $enabled, string $now): void;
    /**
     * MFA configuration for a user.
     * @return array{email_enabled:bool,totp_enabled:bool,totp_secret:string,totp_backup_codes:array<int,string>}
     *   totp_secret is the stored (encrypted-at-rest) value; empty when unset.
     */
    public function getUserMfa(string $userId): array;
    /**
     * Persist an authenticator (TOTP) secret and its enabled flag. When $enabled is true the
     * implementation must disable email MFA (single primary MFA method per user).
     * @param array<int,string> $backupCodeHashes password-hashed one-time recovery codes
     */
    public function setUserTotp(string $userId, string $secretEnc, bool $enabled, array $backupCodeHashes, string $now): void;
    /** Replace the stored one-time backup code hashes (e.g. after consuming one). */
    public function setUserTotpBackupCodes(string $userId, array $backupCodeHashes, string $now): void;
    /** Remove the authenticator secret, disable it, and clear backup codes. */
    public function disableUserTotp(string $userId, string $now): void;
    /** True if user must set a new password on next login (e.g. created with temp password). */
    public function getUserMustChangePassword(string $userId): bool;
    public function setUserMustChangePassword(string $userId, bool $must, string $now): void;
    public function upsertUserProfile(string $userId, string $fullName, string $companyName, string $now): void;
    public function setUserProfilePreferences(string $userId, string $timezone, string $dateLocale, string $now): void;
    public function createUser(string $id, string $email, string $passwordHash, string $now, string $fullName = '', string $companyName = '', bool $localPasswordAuth = true): void;
    public function updateUserPassword(string $userId, string $passwordHash): void;
    public function setUserAccountStatus(string $userId, string $status): void;
    /** Get user type: 'user' | 'reseller' | 'nonprofit'. Admin is separate (admin_users). */
    public function getUserType(string $userId): string;
    /** Set user type. */
    public function setUserType(string $userId, string $userType): void;
    /** Find an external identity by provider and subject. Returns user_id + profile fields when found. */
    public function findExternalIdentity(string $provider, string $providerSub): ?array;
    /** Create or update a provider identity link for a user. */
    public function upsertExternalIdentity(string $id, string $userId, string $provider, string $providerSub, string $email, string $now): void;
    /**
     * Rows in external_identities whose user_id does not match any users.id (e.g. user deleted in admin).
     * OAuth for that provider/sub can fail until the row is removed or relinked.
     *
     * @return list<array{id:string,user_id:string,provider:string,provider_sub:string,email:string,created_at:string,last_login_at:string}>
     */
    public function listOrphanedExternalIdentities(): array;

    // Licenses
    public function getLicenseByKey(string $key): ?array;
    public function getLicenseById(string $id): ?array;
    public function getLicenseIdByKey(string $key): ?string;
    public function getLicenseOwner(string $licenseId): ?string;
    public function insertLicense(string $id, string $licenseKey, string $userId, string $planId, int $seats, string $now, string $expiresAt = ''): void;
    /** Update seat limit for an existing license. */
    public function updateLicenseSeats(string $licenseId, int $seats): void;
    /** Update plan and/or expiry. If license is perpetual (expires_at empty), newExpiresAt must be empty (cannot downgrade to subscription). */
    public function updateLicensePlanAndExpiry(string $licenseId, string $planId, string $expiresAt, string $now): void;
    /** Delete a license and its activations, machine_inventory, renewal_reminders, and payment references. Cannot be undone. */
    public function deleteLicense(string $licenseId): void;
    /** Count active machines for a license (for validation when reducing seats). */
    public function countActivationsForLicense(string $licenseId): int;
    /** Check if a renewal reminder was already sent for this license and type (7d, 3d, 1d, expired). */
    public function hasRenewalReminderSent(string $licenseId, string $reminderType): bool;
    /** Record that a renewal reminder was sent. */
    public function recordRenewalReminderSent(string $licenseId, string $reminderType, string $now): void;
    /** One trial per email forever (even if account deleted). */
    public function hasTrialUsed(string $email): bool;
    public function recordTrialUsed(string $email, string $now): void;
    /**
     * Atomically claim the single trial license for a user. Wraps the
     * "no existing trial license, no trial_used_emails row, then insert both"
     * sequence in a transaction protected by a unique partial index on
     * licenses(user_id) WHERE plan_id='trial'. Required so two concurrent
     * /api/store/checkout calls cannot both grant a trial (W2.1).
     *
     * Returns one of:
     *   ['claimed' => true]
     *   ['claimed' => false, 'reason' => 'trial_already_used'] (email seen)
     *   ['claimed' => false, 'reason' => 'user_already_has_trial'] (DB unique
     *     index hit; another concurrent request just won)
     */
    public function claimTrialIfFirst(string $userId, string $email, string $licenseId, string $licenseKey, string $expiresAt, string $now): array;
    /** Check if a payment was already recorded for this provider + id (idempotent checkout). */
    public function hasPaymentByProviderId(string $provider, string $providerPaymentId): bool;
    /** Idempotent record of a Stripe webhook event id. Returns true on first sight, false on replay. */
    public function markStripeEventProcessedIfNew(string $eventId, string $eventType, string $now): bool;
    /** Find license created by a Stripe checkout session, payment_intent, charge, or invoice id. */
    public function findLicenseByStripePaymentId(string $stripeId): ?array;
    /** Mark a license as refunded/disputed (status='refunded', expires_at=now). */
    public function markLicenseRefunded(string $licenseId, string $reason, string $now): void;
    /**
     * Create license and payment record if this payment id not already seen.
     * Returns ['created' => bool, 'licenseKey' => ?string]. On duplicate payment, licenseKey is null unless params include
     * returnExistingLicenseKey => true (server-to-server only, e.g. reseller idempotent API). Browser-facing flows must never rely on duplicate licenseKey.
     */
    public function createLicenseAndPaymentIfNew(array $params): array;

    /** Stripe Customer id (cus_...) for Customer Billing Portal; empty if none. */
    public function getUserStripeCustomerId(string $userId): ?string;
    public function setUserStripeCustomerId(string $userId, string $customerId, string $now): void;
    public function findLicenseIdByStripeSubscriptionId(string $subscriptionId): ?string;
    /**
     * Partial update of Stripe-linked fields on a license. Only keys present in $patch are updated.
     * Allowed keys: expiresAt, stripeCustomerId, stripeSubscriptionId, subscriptionStatus, subscriptionCancelAtPeriodEnd (bool), licenseStatus (e.g. active|expired).
     */
    public function patchLicenseStripeBilling(string $licenseId, array $patch, string $now): void;
    /** Extend subscription license after invoice paid; idempotent by invoice id. Returns true if a row was updated. */
    public function applyStripeSubscriptionInvoicePaid(string $invoiceId, string $subscriptionId, int $amountCents, string $currency, string $expiresAtIso, string $now): bool;

    /** List payments with optional date range. $opts: fromDate, toDate (ISO strings). */
    public function listPayments(array $opts = []): array;

    // Activations / machines
    public function hasActivation(string $licenseId, string $machineId): bool;
    public function getActivation(string $licenseId, string $machineId): ?array;
    public function touchActivationWithSeatLimit(string $licenseId, string $machineId, string $machineName, int $seatLimit, string $now): array;
    public function touchActivation(string $licenseId, string $machineId, string $machineName, string $now): void;
    public function deleteActivation(string $licenseId, string $machineId): void;
    public function upsertMachineInventory(string $id, string $userId, string $licenseId, string $machineId, string $machineName, string $now): void;

    // Signup flow
    public function insertSignupPending(string $ticket, string $email, string $pwHash, string $fullName, int $expiresEpoch, string $now, string $agreementVersion): void;
    public function insertEmailChallenge(string $id, string $ticket, string $purpose, string $email, string $userId, string $codeHash, int $expiresEpoch, string $now): void;
    public function getEmailChallenge(string $ticket, string $purpose): ?array;
    public function getSignupPending(string $ticket): ?array;
    public function createUserFromSignup(string $uid, array $pending, string $now): void;

    // Site / releases / updates
    public function getSiteSetting(string $key): ?string;
    public function upsertSiteSetting(string $key, string $value, string $now): void;
    public function getPublishedRelease(string $channel = 'stable', string $productType = 'agent'): ?array;
    public function addUpdateEvent(array $evt): void;
    /** Recent agent update install/report events for admin review. */
    public function listUpdateEvents(int $limit = 100, int $offset = 0): array;
    public function upsertRelease(string $id, string $version, string $channel, string $downloadUrl, string $sha256, string $notes, string $now, bool $published, string $productType = 'agent'): void;
    /** Unpublish all releases for the given channel and product type (call before publishing a new one). */
    public function unpublishReleases(string $channel, string $productType = 'agent'): void;
    /** Set a release's published state (true = publish, false = hide). When publishing, unpublishes others for same channel+productType. */
    public function setReleasePublished(string $version, string $channel, string $productType, bool $published): void;
    public function listReleases(): array;
    /** List all releases (including unpublished) for admin. */
    public function listAllReleases(): array;
    /** Delete a release by version, channel, and product type. */
    public function deleteRelease(string $version, string $channel, string $productType = 'agent'): void;

    // Admin
    public function listUsers(): array;
    public function listLicenses(): array;
    public function listActivations(): array;
    public function listAdminUserIds(): array;
    public function grantAdmin(string $userId, string $now): void;
    public function revokeAdmin(string $userId): void;
    public function isAdmin(string $userId): bool;
    public function deleteUserCascade(string $userId): void;

    // Activity / analytics
    public function addActivityLog(string $eventType, string $ip, string $path, string $detail, string $now): void;
    public function upsertActivitySummary(string $period, array $delta): void;
    public function getActivitySummary(int $hoursBack = 24): array;
    public function getActivitySummaryByPeriod(int $hoursBack = 24): array;
    public function listActivityLog(array $opts = []): array;
    public function deleteActivityLogById($id): bool;
    public function resetActivitySummary(int $hoursBack = 24): int;
    /** Delete all activity log entries. Returns count deleted. */
    public function clearAllActivityLog(): int;

    /** Delete activity_log rows with created_at strictly before $createdBeforeIso (UTC). Returns rows removed. */
    public function deleteActivityLogOlderThan(string $createdBeforeIso): int;

    /** Delete audit_log rows where type is auth.* or attack.* and created_at strictly before cutoff. Returns rows removed. */
    public function deleteSecurityAuditOlderThan(string $createdBeforeIso): int;

    /** Add audit event for admin/reseller actions. */
    public function addAuditEvent(string $eventType, string $detail, string $now): void;

    /** List audit events with optional event type prefix (e.g. auth.). Returns [{ id, createdAt, eventType, detail }, ...]. */
    public function listAuditEvents(string $eventTypePrefix = '', int $limit = 200): array;

    /** Newest-first audit rows for portal auth and security (event types auth.* and attack.*). */
    public function listSecurityAuditEvents(int $limit = 200): array;

    // Alerts
    public function createAlert(string $id, ?string $userId, string $scope, string $type, string $severity, string $title, string $message, string $detailJson, string $now, ?string $expiresAt): void;
    public function listAlertsForUser(string $userId, bool $isAdmin, int $limit = 50, int $offset = 0): array;
    public function countUnreadAlerts(string $userId, bool $isAdmin): int;
    public function markAlertRead(string $alertId, string $userId, bool $isAdmin): bool;
    /** Mark all alerts for this user as read. Returns count marked. */
    public function markAllAlertsRead(string $userId, bool $isAdmin): int;
    public function hasRecentRenewalAlert(string $userId, string $licenseId, int $hours = 24): bool;

    // BSAFE Manager connection keys (Bearer bsm_… + X-BSAFE-Manager-App-Id: bsapp_… when app_public_id set)
    /** @return list<array{id:string,appPublicId:string,label:string,createdAt:string,lastUsedAt:?string}> */
    public function listManagerConnectionTokens(string $userId): array;
    /** @return array{id:string,plainToken:string,appPublicId:string} secrets shown once */
    public function createManagerConnectionToken(string $userId, string $label, string $now, string $pepper): array;
    public function deleteManagerConnectionToken(string $userId, string $tokenId): bool;
    public function updateManagerConnectionTokenLabel(string $userId, string $tokenId, string $label): bool;
    /** $managerAppId required when the stored row has app_public_id (new keys); null/empty skips check for legacy rows */
    public function resolveManagerBearerToken(string $plainToken, string $pepper, ?string $managerAppId): ?string;
}
