<?php
/** Account page. HTML only; logic in public/js/account.js */
$base = $basePath ?? '';
$portalAuthed = !empty(($GLOBALS['bsafe_portal_auth'] ?? [])['authenticated']);
$accountOverviewJson = 'null';
if ($portalAuthed) {
    $store = $GLOBALS['bsafe_store'] ?? null;
    $uid = ($GLOBALS['bsafe_portal_auth']['userId'] ?? null);
    if ($store && is_string($uid) && $uid !== '') {
        $overview = $store->getAccountOverview($uid);
        if ($overview) {
            $accountOverviewJson = json_encode(
                $overview,
                JSON_UNESCAPED_UNICODE | JSON_HEX_TAG | JSON_HEX_AMP | JSON_HEX_APOS | JSON_HEX_QUOT
            ) ?: 'null';
        }
    }
}
?>
<div class="wrap">
  <header class="portal-page-header">
  <h1>My Account</h1>
  <p class="subtitle">Manage your profile, licenses, activations, and security. Each area is grouped below in tabs, similar to the Admin console.</p>
  </header>
  <div id="noauth" class="msg msg-error<?= $portalAuthed ? ' hidden' : '' ?>">Not signed in. <a href="<?= $base ?>/login?redirect=<?= urlencode($base . '/account') ?>" style="color:#fca5a5">Sign in</a> first to see your account tabs.</div>
  <div id="accountLoadError" class="msg msg-error hidden"></div>
  <div id="authed" class="<?= $portalAuthed ? '' : 'hidden' ?>" data-server-authed="<?= $portalAuthed ? '1' : '0' ?>">
    <script type="application/json" id="bsafe-account-overview"><?= $accountOverviewJson ?></script>
    <nav class="admin-tabs account-tabs" role="tablist" aria-label="Account sections">
      <a href="#profile" class="account-tab-link admin-tab-active" data-account-tab="profile" role="tab" aria-selected="true" aria-controls="account-panel-profile" id="tab-label-profile">Profile</a>
      <a href="#licensing" class="account-tab-link" data-account-tab="licensing" role="tab" aria-selected="false" aria-controls="account-panel-licensing" id="tab-label-licensing">Licences</a>
      <a href="#devices" class="account-tab-link" data-account-tab="devices" role="tab" aria-selected="false" aria-controls="account-panel-devices" id="tab-label-devices">Devices</a>
      <a href="#manager" class="account-tab-link" data-account-tab="manager" role="tab" aria-selected="false" aria-controls="account-panel-manager" id="tab-label-manager">BSAFE Manager</a>
      <a href="#security" class="account-tab-link" data-account-tab="security" role="tab" aria-selected="false" aria-controls="account-panel-security" id="tab-label-security">Security</a>
    </nav>

    <div id="account-panel-profile" class="account-tab-panel" role="tabpanel" aria-labelledby="tab-label-profile" aria-hidden="false">
    <div class="card">
      <h3>Profile</h3>
      <div class="row">
        <div><label for="fullName">Full name</label><input id="fullName"></div>
        <div><label for="company">Company</label><input id="company"></div>
      </div>
      <div class="row mt-1">
        <div><label for="currentEmail">Current email</label><input id="currentEmail" readonly></div>
      </div>
      <div class="mfa-section mt-1" id="mfaSection">
        <h4 style="margin:.6rem 0 .2rem">Two-factor authentication</h4>
        <p class="text-muted" style="font-size:.85rem;margin:.1rem 0 .5rem">Add a second step at sign-in. Choose one method.</p>
        <div class="mfa-methods" style="display:flex;flex-wrap:wrap;gap:1rem">
          <label style="display:inline-flex;align-items:center;gap:.35rem;width:auto"><input type="radio" name="mfaMethod" value="none" style="width:auto;display:inline">Off</label>
          <label style="display:inline-flex;align-items:center;gap:.35rem;width:auto"><input type="radio" name="mfaMethod" value="email" style="width:auto;display:inline">Email code</label>
          <label style="display:inline-flex;align-items:center;gap:.35rem;width:auto"><input type="radio" name="mfaMethod" value="authenticator" style="width:auto;display:inline">Authenticator app</label>
        </div>
        <div id="mfaStatus" class="text-muted" style="font-size:.85rem;margin-top:.4rem"></div>

        <div id="totpSetup" class="hidden mt-1" style="border:1px solid #374151;border-radius:8px;padding:.8rem">
          <h4 style="margin:.1rem 0 .3rem">Set up authenticator app</h4>
          <p class="text-muted" style="font-size:.85rem;margin:.2rem 0">Scan the QR code with Google Authenticator, 1Password, Authy, or a similar app. Can't scan? Enter the setup key manually.</p>
          <div id="totpQr" style="background:#fff;display:inline-block;padding:.4rem;border-radius:6px;line-height:0"></div>
          <p style="margin:.6rem 0 .2rem;font-size:.85rem">Setup key</p>
          <code id="totpSecret" style="display:inline-block;word-break:break-all;background:rgba(0,0,0,.25);padding:.35rem .5rem;border-radius:4px;letter-spacing:.05em"></code>
          <label class="mt-1" for="totpCode">Enter the 6-digit code from the app to confirm</label>
          <input id="totpCode" maxlength="6" inputmode="numeric" autocomplete="one-time-code" placeholder="000000" style="max-width:160px">
          <div style="display:flex;gap:.5rem;margin-top:.4rem">
            <button id="totpConfirmBtn" type="button">Confirm and enable</button>
            <button id="totpCancelBtn" type="button" class="btn-outline">Cancel</button>
          </div>
        </div>

        <div id="totpBackup" class="hidden mt-1" style="border:1px solid #374151;border-radius:8px;padding:.8rem">
          <h4 style="margin:.1rem 0 .3rem">Save your backup codes</h4>
          <p class="text-muted" style="font-size:.85rem;margin:.2rem 0">Keep these somewhere safe. Each code works once if you lose access to your authenticator. They are shown only now.</p>
          <ul id="totpBackupList" style="font-family:monospace;font-size:.95rem;columns:2;list-style:none;padding:0;margin:.3rem 0"></ul>
          <div style="display:flex;gap:.5rem">
            <button id="totpBackupDoneBtn" type="button">I've saved them</button>
            <button id="totpBackupCopyBtn" type="button" class="btn-outline">Copy codes</button>
          </div>
        </div>

        <div id="totpManage" class="hidden mt-1">
          <button id="totpRegenBtn" type="button" class="btn-outline btn-sm">Regenerate backup codes</button>
        </div>
      </div>
      <div class="row mt-1">
        <div><label for="timezone">Timezone</label><select id="timezone"></select></div>
        <div><label for="dateLocale">Date format</label><select id="dateLocale">
          <option value="">Browser default</option>
          <option value="en-AU">Australia (dd/mm/yyyy)</option>
          <option value="en-GB">UK (dd/mm/yyyy)</option>
          <option value="en-US">US (mm/dd/yyyy)</option>
          <option value="en-CA">Canada (dd/mm/yyyy)</option>
          <option value="de-DE">Germany (dd.mm.yyyy)</option>
          <option value="fr-FR">France (dd/mm/yyyy)</option>
          <option value="ja-JP">Japan (yyyy/mm/dd)</option>
        </select></div>
      </div>
      <p class="text-muted mt-1" style="font-size:.85rem">Times use your timezone. Date order comes from Date format below, or Browser default (your browser language). If you leave Browser default, Australia and NZ timezones use dd/mm/yyyy-style order.</p>
      <button id="saveProfileBtn">Save profile</button>
      <p class="text-muted mt-1" style="font-size:.9rem"><a href="<?= $base ?>/refund-policy" target="_blank" rel="noopener">Refund policy</a> &middot; <a href="<?= $base ?>/user-agreement" target="_blank" rel="noopener">User Agreement</a></p>
    </div>
    <div id="resellerCard" class="card hidden" style="border-left:4px solid #7aa2f7">
      <h3>Reseller account</h3>
      <div id="resellerCardBody" class="text-muted"></div>
      <p class="mt-1"><a id="resellerFaqLink" href="">Reseller FAQ</a> - discount tiers and how to qualify for better rates.</p>
    </div>
    </div>

    <div id="account-panel-licensing" class="account-tab-panel hidden" role="tabpanel" aria-labelledby="tab-label-licensing" aria-hidden="true">
    <div class="card">
      <h3>Licenses</h3>
      <p class="text-muted mb-1" style="font-size:.88rem">Each row is one license (by plan). Click to open it and reveal the key, then use Copy to paste into BSAFE Manager.</p>
      <div id="licList" class="text-muted hydrate-pending"><span class="bsafe-spinner"></span> Loading...</div>
    </div>
    <div id="billingPortalCard" class="card hidden">
      <h3>Subscription &amp; billing</h3>
      <p class="text-muted mb-1">Open Stripe&apos;s secure customer portal to update your payment method, download invoices, or <strong>cancel your subscription</strong>. You keep access until the end of the billing period you already paid for.</p>
      <button type="button" id="billingPortalBtn">Manage subscription &amp; payment methods</button>
      <span id="billingPortalStatus" class="text-muted" style="margin-left:.5rem"></span>
    </div>
    </div>

    <div id="account-panel-devices" class="account-tab-panel hidden" role="tabpanel" aria-labelledby="tab-label-devices" aria-hidden="true">
    <div class="card">
      <h3>Machines</h3>
      <div id="machList" class="text-muted hydrate-pending"><span class="bsafe-spinner"></span> Loading...</div>
    </div>
    <div class="card">
      <h3>Linked identities</h3>
      <div id="idList" class="text-muted hydrate-pending"><span class="bsafe-spinner"></span> Loading...</div>
    </div>
    </div>

    <div id="account-panel-manager" class="account-tab-panel hidden" role="tabpanel" aria-labelledby="tab-label-manager" aria-hidden="true">
    <div class="card">
      <h3>BSAFE Manager connection</h3>
      <p class="text-muted mb-1">Each on-prem BSAFE Manager that should show your licensing overview needs a pair of values (similar to Microsoft Entra): a <strong>manager app ID</strong> (<code>bsapp_</code>…) and a one-time <strong>manager key</strong> (<code>bsm_</code>…). In the Manager, open <strong>Settings</strong> and paste both under the licensing portal section. You can see the app ID again in the table below; the secret key is shown only once. Revoke a row if a manager is decommissioned or exposed. Up to 20 pairs per account.</p>
      <div class="row">
        <div><label for="mgrKeyLabel">Label (optional)</label><input id="mgrKeyLabel" type="text" placeholder="e.g. HQ backup server" maxlength="120" autocomplete="off"></div>
      </div>
      <button type="button" id="mgrKeyCreateBtn">Generate connection key</button>
      <div id="mgrKeyNewWrap" class="hidden mt-1" style="word-break:break-all">
        <p class="mb-1"><strong>Copy both values into BSAFE Manager now.</strong> The manager key is shown only once.</p>
        <p class="mb-1">Manager app ID: <code id="mgrKeyNewAppVal"></code> <button type="button" class="btn-outline btn-sm" id="mgrKeyCopyAppBtn">Copy</button></p>
        <p class="mb-0">Manager key: <code id="mgrKeyNewKeyVal"></code> <button type="button" class="btn-outline btn-sm" id="mgrKeyCopyKeyBtn">Copy</button></p>
      </div>
      <p id="mgrKeyStatus" class="text-muted mt-1" style="font-size:.9rem"></p>
      <h4 class="mt-1" style="font-size:1rem">Active keys</h4>
      <div id="mgrKeyList" class="text-muted hydrate-pending"><span class="bsafe-spinner"></span> Loading...</div>
    </div>
    </div>

    <div id="account-panel-security" class="account-tab-panel hidden" role="tabpanel" aria-labelledby="tab-label-security" aria-hidden="true">
    <div id="cardChangePassword" class="card">
      <h3>Change password</h3>
      <label for="currentPw">Current password</label>
      <div class="pw-wrap"><input id="currentPw" type="password" placeholder="Enter current password" autocomplete="current-password" maxlength="256"></div>
      <label for="newPw">New password</label>
      <div class="pw-wrap"><input id="newPw" type="password" placeholder="Min 8 chars, upper, lower, digit" autocomplete="new-password" maxlength="256"></div>
      <label for="newPw2">Confirm new password</label>
      <div class="pw-wrap"><input id="newPw2" type="password" placeholder="Repeat new password"></div>
      <button id="changePwBtn">Update password</button>
      <p class="text-muted mt-1">Use a strong password (8+ chars, upper, lower, digit).</p>
    </div>
    <div id="cardExternalPasswordNotice" class="card hidden" style="border-left:4px solid #7aa2f7">
      <h3>Sign-in with Google or Microsoft</h3>
      <p class="text-muted mb-0">This account uses an external provider for sign-in, not a BSAFE portal password. You cannot change your Google or Microsoft password here. To add a password for this site only, use <strong>Forgot password</strong> on the login page with this email address.</p>
    </div>
    <div class="card" style="border-color:#dc2626">
      <h3 style="color:#dc2626">Delete account</h3>
      <p class="text-muted mb-1">Permanently delete your account and all associated data (licenses, machines, profile). This cannot be undone.</p>
      <div id="delPwWrap">
        <label for="delPw">Confirm your password to delete</label>
        <div class="pw-wrap" style="max-width:20rem"><input id="delPw" type="password" placeholder="Enter your password" autocomplete="current-password"></div>
      </div>
      <div id="delConfirmEmailWrap" class="hidden">
        <label for="delConfirmEmail">Type your full account email to confirm</label>
        <div class="pw-wrap" style="max-width:24rem"><input id="delConfirmEmail" type="email" inputmode="email" autocomplete="off" placeholder="Same as your profile email"></div>
      </div>
      <button id="deleteAccountBtn" style="background:#dc2626;margin-top:.5rem">Delete my account</button>
    </div>
    </div>

    <div id="upgrade-modal" class="hidden" style="position:fixed;inset:0;background:rgba(0,0,0,.6);display:none;align-items:center;justify-content:center;z-index:1000">
      <div class="card" style="max-width:28rem;margin:1rem">
        <h3>Upgrade or change plan</h3>
        <p class="text-muted mb-1">Upgrade to a higher plan or convert your subscription to perpetual. Cannot change perpetual back to subscription.</p>
        <div id="upgrade-form">
          <label for="upgrade-new-plan">New plan</label>
          <select id="upgrade-new-plan"></select>
          <label for="upgrade-new-type">License type</label>
          <select id="upgrade-new-type">
            <option value="perpetual">Perpetual (one-time)</option>
            <option value="subscription">Subscription (monthly, auto-renew)</option>
          </select>
          <label for="upgrade-seats">Seats</label>
          <input type="number" id="upgrade-seats" min="1" max="500" value="1">
          <label for="upgrade-payment">Payment method</label>
          <select id="upgrade-payment">
            <option value="card">Card</option>
            <option value="paypal">PayPal</option>
          </select>
          <p id="upgrade-price" class="text-muted mt-1"></p>
          <div style="margin-top:1rem;display:flex;gap:.5rem">
            <button type="button" id="upgrade-pay-btn" class="btn">Pay and upgrade</button>
            <button type="button" id="upgrade-cancel" class="btn-outline">Cancel</button>
          </div>
        </div>
      </div>
    </div>
  </div>
</div>
