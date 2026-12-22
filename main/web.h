// The device's own small web page (port 80): connect Wi-Fi (in setup mode), connect an assistant, sign in to Home Assistant.
//   GET  /connect          the configuration for an MCP client, a box to send a message, a new key
//   GET  /connect/mcp.json that configuration as a file
//   GET  /hapanel_mcp.zip  the MCP server it runs (no code needed: it holds nothing of this panel's)
//   GET  /               what the device is doing, and the forms
//   POST /wifi           ssid, password -> saved and joined
//   POST /ha             url -> redirect to Home Assistant's sign-in page
//   GET  /auth/callback  Home Assistant sends the browser back here with code and state
#pragma once
void web_start(void);
