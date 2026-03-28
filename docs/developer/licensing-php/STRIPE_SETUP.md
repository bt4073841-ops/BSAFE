# Stripe setup for the BSAFE licensing portal (`licensing-php`)

This portal charges in **USD** with Checkout **mode=payment** (one-time payment per purchase). A “subscription” in the store is a **time-limited license** in your database, not a Stripe Billing subscription. Webhooks still provision licenses only after Stripe confirms payment.

Using **Stripe Product + Price** IDs is recommended: checkout line items reference fixed `price_...` values; the browser never sends amounts.

## 1. Stripe account and API keys

1. In [Stripe Dashboard](https://dashboard.stripe.com/), use **Test mode** first.
2. Go to **Developers → API keys**.
3. Copy the **Secret key** (`sk_test_...`) into **Admin → Products → Billing → Stripe secret key**.

## 2. Products and Prices (catalog)

For each paid plan you sell (`home`, `small_business`, `enterprise` by default), create **two** one-time prices in Stripe: **subscription term** (monthly-style per-seat rate) and **perpetual** (per-seat outright), matching the cents in **Admin → Products and pricing**.

### Per-seat unit amounts

In Stripe, each Price’s **unit amount** must be the **price for one seat** in the smallest currency unit (cents for USD). At checkout the portal sets **quantity = number of seats**, so total charged = unit amount × seats.

### Create a Product

1. **Product catalog → Products → Add product**.
2. Name e.g. `BSAFE Home (licensing portal)`.
3. You can add one or more Prices on the same product (recommended) or split Products per plan; either works as long as Price IDs are mapped correctly.

### Create one-time Prices

For each plan and billing choice:

1. On the product, **Add another price**.
2. **Pricing model**: One time.
3. **Price**: enter the **per-seat** amount (e.g. $7.99 → `799` cents if that is your portal list price for Home subscription term).
4. Currency: **USD**.
5. Save and copy the **Price ID** (`price_...`).

Repeat for:

- `home` → subscription-term per seat + perpetual per seat  
- `small_business` → same  
- `enterprise` → same  

**Important:** After you change prices in **Admin → Products and pricing**, update the Stripe Price **or** create new Prices and update the JSON map (Stripe does not let you change unit amount on an existing price).

**Currency:** Webhook and fulfillment expect **USD** (`checkout.session.completed` is skipped for other currencies). Create Prices in **USD** only for the mapped catalog flow.

## 3. Webhook (source of truth for provisioning)

1. **Developers → Webhooks → Add endpoint**.
2. **Endpoint URL**: `https://your-license-host.example.com/path/to/api/store/webhook`  
   Use the same path prefix as your deployed `api.php` (if the app lives at `https://host/licensing/api.php`, the route is still `/api/store/webhook` relative to how your server routes to `api.php`).
3. **Events**: at minimum select **checkout.session.completed**.  
   (The code may listen for other events; extra events are harmless.)
4. After creating the endpoint, open it and reveal **Signing secret** (`whsec_...`).
5. Paste it into **Admin → Billing → Stripe webhook secret**.

Until the webhook is configured and verified, the success page can still call **complete-session** as a fallback; production should rely on the webhook.

## 4. Map Price IDs in the portal (Admin)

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

Rules enforced by the portal:

- Keys are plan ids (`home`, `small_business`, `enterprise`, …).
- Values are Stripe Price IDs (`price_...`).
- Catalog Prices are used only when the **per-seat amount** being charged equals your **list** price from the merged plan (including **Admin → Products** overrides). **Nonprofit** and **reseller** custom rates still use server-built checkout lines so you are not forced to maintain separate Stripe Prices for every discount.

## 5. Go live

1. Complete Stripe **activation** for your business.
2. Switch Dashboard to **Live mode**.
3. Create the same Products/Prices in **live** (test Price IDs do not work in live).
4. Replace **secret key** and **webhook signing secret** with **live** values.
5. Add a **live** webhook endpoint URL pointing at your production host.

## 6. Optional: Stripe Billing (true recurring subscriptions)

The current portal does **not** use Stripe subscriptions or `mode=subscription`. Moving to Stripe Billing would mean new webhook handling (`customer.subscription.*`, invoices), syncing renewal state to license expiry, and a larger change than mapping Price IDs. If you need that later, plan it as a separate project.

## Reference (Stripe docs)

- [Products and prices](https://docs.stripe.com/products-prices/overview)
- [Stripe Checkout](https://docs.stripe.com/payments/checkout)
- [Checkout Session API](https://docs.stripe.com/api/checkout/sessions/create)
- [Webhooks](https://docs.stripe.com/webhooks)
