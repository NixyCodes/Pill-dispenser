# Firebase Setup — Smart Pill Dispenser

---

## PART 1 — Create Firebase Project

1. Go to https://console.firebase.google.com
2. Click **Add project**
3. Name it e.g. `smart-pill-dispenser`
4. Disable Google Analytics (not needed) → **Create project**

---

## PART 2 — Enable Realtime Database

1. Left sidebar → **Build** → **Realtime Database**
2. Click **Create Database**
3. Choose a region (us-central1 is fine)
4. Start in **test mode** (allows open read/write during development)
5. Click **Enable**

### Database Rules (paste into the Rules tab)

**Development (open — use only on your home network):**
```json
{
  "rules": {
    ".read": true,
    ".write": true
  }
}
```

**Production (requires anonymous auth — more secure):**
```json
{
  "rules": {
    ".read":  "auth != null",
    ".write": "auth != null"
  }
}
```

### Initial Database Structure

In the **Data** tab, click the **+** icon next to your database URL and
import this JSON (use the three-dot menu → **Import JSON**):

```json
{
  "alarms": {
    "0": { "h": 8,  "m": 0,  "comp": 1 },
    "1": { "h": 17, "m": 15, "comp": 2 },
    "2": { "h": 20, "m": 0,  "comp": 3 }
  },
  "status": {
    "state":       "IDLE",
    "nextAlarm":   "08:00 C1",
    "lastSeen":    "00:00:00",
    "alertActive": false,
    "countdown":   0,
    "compartment": 0
  }
}
```

---

## PART 3 — Enable Anonymous Authentication

The ESP32 firmware signs in anonymously so it can write to the database.

1. Left sidebar → **Build** → **Authentication**
2. Click **Get started**
3. **Sign-in method** tab → **Anonymous** → toggle **Enable** → **Save**

---

## PART 4 — Get Your Credentials

### Web API Key + App Config (for index.html)

1. Click the gear icon → **Project settings**
2. Scroll to **Your apps** → click `</>` (Web app)
3. Register the app (name it `pill-dashboard`)
4. Copy the `firebaseConfig` object shown — you will paste it into `index.html`

### Database URL (for main.ino)

Format: `https://YOUR-PROJECT-ID-default-rtdb.firebaseio.com`

Find it in **Realtime Database** → **Data** tab (shown at the top).

### Web API Key (for main.ino)

**Project settings** → **General** tab → **Web API Key**

---

## PART 5 — Update Firmware (main.ino)

At the top of `main.ino`, fill in the four defines:

```cpp
#define WIFI_SSID        "your_wifi_name"
#define WIFI_PASSWORD    "your_wifi_password"
#define FIREBASE_API_KEY "AIzaSy..."          // from Project Settings
#define FIREBASE_DB_URL  "https://your-project-id-default-rtdb.firebaseio.com"
```

Upload to ESP32 via Arduino IDE. Open Serial Monitor at 115200 baud.
You should see:
```
[WiFi] IP: 192.168.x.x
[FB] Anonymous sign-up OK
[FB] pullAlarms: ...
```

---

## PART 6 — Update Dashboard (index.html)

In `web/public/index.html`, replace the placeholder `firebaseConfig`:

```js
const firebaseConfig = {
  apiKey:            "AIzaSy...",
  authDomain:        "your-project-id.firebaseapp.com",
  databaseURL:       "https://your-project-id-default-rtdb.firebaseio.com",
  projectId:         "your-project-id",
  storageBucket:     "your-project-id.appspot.com",
  messagingSenderId: "123456789",
  appId:             "1:123...:web:abc..."
};
```

Paste the entire `firebaseConfig` object from the Firebase console.

---

## PART 7 — Deploy Dashboard to Firebase Hosting

### One-time setup

```bash
# Install Firebase CLI (requires Node.js)
npm install -g firebase-tools

# Login to your Google account
firebase login

# Navigate to the web folder
cd web

# Initialize hosting (answer the prompts)
firebase init hosting
# - Use an existing project → select your pill dispenser project
# - Public directory → public         (already correct)
# - Single-page app → No
# - Overwrite public/index.html → No  (keep your file)
```

### Deploy

```bash
cd web
firebase deploy --only hosting
```

After deploy, you get a URL like:
`https://your-project-id.web.app`

Open it in any browser. The dashboard updates in real-time.

### Redeploy after changes

```bash
cd web
firebase deploy --only hosting
```

---

## PART 8 — Verify Everything Works

1. Power on the ESP32 — Serial Monitor shows `[FB] Anonymous sign-up OK`
2. Open the dashboard URL — status card shows **IDLE**
3. Edit an alarm in the dashboard → Save
4. Within 30 seconds the ESP32 Serial Monitor shows `[FB] Alarm X updated`
5. When an alarm fires: dashboard flips to **DISPENSING**, countdown runs,
   browser notification pops up (if permission granted)

---

## Troubleshooting

| Problem | Fix |
|---|---|
| `[FB] Sign-up failed: CONFIGURATION_NOT_FOUND` | Check FIREBASE_API_KEY in main.ino |
| `[FB] pullAlarms: path not exist` | Import the initial JSON into the database |
| Dashboard shows no data | Check firebaseConfig in index.html — all fields required |
| Notifications not showing | Browser must be open; check notification permission in browser settings |
| Device shows `[W-]` on OLED | Wrong WiFi credentials or out of range |
