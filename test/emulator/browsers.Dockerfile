# Real browsers (Chromium, WebKit, Firefox) for the emulator's browser scenario: Playwright's image ships the browsers
# and Python, and this adds the Python package of the same version.
FROM mcr.microsoft.com/playwright/python:v1.61.0-noble
RUN pip install --no-cache-dir --break-system-packages playwright==1.61.0
