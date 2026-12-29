# SNTP Time Sync

Connects to WiFi and syncs the device clock via NTP so `new Date()` returns real wall-clock time.

```sh
npm create mikro -- --template sntp
```

## Environment variables

Create a `.env` file:

```
WIFI_SSID=YourNetwork
WIFI_PASSPHRASE=YourPassword
```

`--env-file` copies it to the device, and deletes the device's other variables:

```sh
npx mikro dev --env-file .env
```

Or set the variables one by one:

```sh
npx mikro env set WIFI_SSID YourNetwork --no-secret
npx mikro env set WIFI_PASSPHRASE            # prompts for value (hidden)
```

## Run

```sh
npx mikro dev       # develop on connected device
npx mikro build     # build for deployment
```
