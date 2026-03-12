<?php
/**
 * Coming soon page body. Use with layout for /coming-soon ($basePath set by router).
 */
?>
<div class="hero coming-soon-hero">
  <img src="<?= $basePath ?? '' ?>/images/banner-main.png" alt="BSAFE" class="hero-banner">
  <h1 class="cs-headline">Coming Soon</h1>
  <p class="cs-tagline">We're building enterprise-grade backup and recovery solutions for Microsoft Platforms with friendly licencing, incremental retention schemes, encrypted storage, disk images or bare-metal recovery.</p>
</div>
<style<?= function_exists('bsafe_csp_nonce_attr') ? bsafe_csp_nonce_attr() : '' ?>>
.coming-soon-hero{min-height:70vh;display:flex;flex-direction:column;justify-content:center;align-items:center;padding:3rem 1.5rem 4rem}
.coming-soon-hero .hero-banner{margin-bottom:2rem}
.cs-headline{font-size:clamp(1.75rem,5vw,2.75rem);font-weight:700;color:#f9fafb;letter-spacing:.02em;margin-bottom:.75rem;line-height:1.2;text-shadow:0 0 40px rgba(96,165,250,.2)}
.cs-tagline{color:#9ca3af;font-size:1.1rem;max-width:420px;margin:0 auto 2rem;line-height:1.5}
</style>
