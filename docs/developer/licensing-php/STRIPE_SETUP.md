# Stripe setup for the BSAFE licensing portal (`licensing-php`)

The portal charges in **USD**. **Subscription** purchases use Stripe Checkout in **`subscription`** mode (Stripe Billing: recurring monthly per seat, auto-renew until canceled). **Perpetual** purchases use Checkout **`payment`** mode (one-time). PayPal is only available for perpetual checkouts, not for subscriptions.

You can map fixed Stripe **Price** IDs (`price_...`) via **`stripe_price_map`**, or rely on **dynamic** `price_data` built from **Admin → Products and pricing** when the map is empty or amounts do not match list pricing (nonprofit/reseller discounts always use dynamic lines when the effective price differs).

## 1. Stripe account and API keys

1. In [Stripe Dashboard](https://dashboard.stripe.com/), use **Test mode** first.
2. Go to **Developers → API keys**.
3. Copy the **Secret key** (`sk_test_...`) into **Admin → Products → Billing** (Update button next to Stripe secret key).

## 2. Customer portal (self-serve cancel and card updates)

1. Dashboard → **Settings → [Customer portal](https://dashboard.stripe.com/settings/billing/portal)** (or Billing → Customer portal).
2. Enable the portal and allow **cancel subscription**, **payment methods**, and **invoices** as needed.
3. Repeat for **Live** mode when you go live.

Signed-in users who completed a **card subscription** see **Subscription & billing** on **My Account**; it opens a [billing portal session](https://docs.stripe.com/api/customer_portal/sessions/create) and returns them to `/account`. Requires a stored Stripe **customer** id (`cus_...`) on the user profile (set when the subscription license is created).

## 3. Products and Prices in Stripe

### If you use `stripe_price_map` (catalog checkout)

For each paid plan (`home`, `small_business`, `enterprise` by default), you need **two** USD prices, both **per-seat** unit amounts (cents):

| Map key           | Stripe Price type                                      |
|-------------------|--------------------------------------------------------|
| `subscription`    | **Recurring**, interval **month** (per seat, quantity = seats at checkout) |
| `perpetual`       | **One-time** (per seat, quantity = seats)              |

**Important:** A `subscription` map entry must be a **recurring monthly** Price, not a one-time price, or Checkout will error.

### If you skip the map

Checkout uses **`price_data`** from server pricing (still USD). No Dashboard products required for that path.

### Admin: Stripe catalog (API)

**Admin → Products → Billing** (with a secret key saved) includes **Stripe catalog (API)**: load products/prices from Stripe, map dropdowns to plans, **Push selected plans to Stripe** (creates products with `metadata.bsafe_plan_id`, new prices, updates the map), create/archive products and prices. See [Products API](https://docs.stripe.com/api/products) and [Price object](https://docs.stripe.com/api/prices/object).

## 4. Webhooks

1. **Developers → Webhooks → Add endpoint**.
2. **URL:** `https://your-host/<base-path>/api/store/webhook` (same routing as your `api.php` front controller).
3. **Events to send** (subscribe to all that the server handles):

   - `checkout.session.completed` — create or upgrade license; attach Stripe customer/subscription for subscription mode  
   - `invoice.paid` — renew subscription period on the license  
   - `customer.subscription.updated` — sync status, cancel-at-period-end  
   - `customer.subscription.deleted` — mark subscription ended  
   - `invoice.payment_failed` — user alert for failed payment  

4. Copy the endpoint **Signing secret** (`whsec_...`) into **Admin → Products → Billing** (webhook secret Update button).

Until the webhook is configured, **`GET /api/store/complete-session`** (success page) can still create the license as a fallback **only when the purchaser is signed in** (same portal account as `metadata.userId` on the session). Users who land logged out should sign in and refresh the success page. Production should still rely on the webhook. See **`PAYMENT_AND_CHECKOUT_SECURITY.md`**.

## 5. Map Price IDs (optional)

In **Admin → Products → Billing**, set **stripe_price_map** JSON, for example:

```json
{
  "home": {
    "subscription": "price_xxxxxxxxxxxxxxxx",
    "perpetual": "price_yyyyyyyyyyyyyyyy"
  },
  "small_business": {
    "subscription": "price_aaaaaaaaaaaaaaaa",
    "perpetual": "price_bbbbbbbbbbbbbbbb"
  },
  "enterprise": {
    "subscription": "price_cccccccccccccccc",
    "perpetual": "price_dddddddddddddddd"
  }
}
```

Rules:

- Plan keys: `home`, `small_business`, `enterprise`, … (lowercase identifiers).
- Catalog Prices are used only when the **per-seat** amount being charged equals **list** price from merged plan + **Admin → Products** overrides. Otherwise the server uses dynamic `price_data`.

## 6. Go live

1. Complete Stripe **activation** for your business.
2. Switch Dashboard to **Live mode**.
3. Create live **Products/Prices** (or push from admin), live **webhook**, enable live **Customer portal**.
4. Replace **secret key** and **webhook signing secret** with **live** values in Admin.

## Reference

- [Stripe Checkout](https://docs.stripe.com/payments/checkout) · [Subscriptions with Checkout](https://docs.stripe.com/billing/quickstart)  
- [Customer portal](https://docs.stripe.com/customer-management/integrate-customer-portal)  
- [Webhooks](https://docs.stripe.com/webhooks)
