"""Interactive checks for the external-agent design. Run from the repository root."""

import json
import sys
from pathlib import Path

from playwright.sync_api import sync_playwright

SOURCE = Path("docs/dev/design/manduo-external-agent-1230.html").resolve()


def inspect(page, width, panel, state):
    overflow = page.evaluate("""() => [...document.querySelectorAll('html, body, header, nav, main, .active.panel *')]
      .filter(x => x.clientWidth && x.scrollWidth > x.clientWidth + 1)
      .map(x => [x.tagName, x.id, x.className, x.clientWidth, x.scrollWidth, x.innerText?.slice(0,30)])""")
    if overflow:
        print(width, panel, state, overflow[:5])
    return len(overflow)


def main():
    OUT = Path(sys.argv[1])
    OUT.mkdir(parents=True, exist_ok=True)
    with sync_playwright() as p:
        browser = p.chromium.launch()
        print("Chromium", browser.version)
        errors = []
        total = 0
        for width in (1280, 390):
            page = browser.new_page(viewport={"width": width, "height": 844})
            page.on("pageerror", lambda error: errors.append(str(error)))
            page.goto(SOURCE.as_uri())
            for panel in ("d1", "d2", "d3", "d4"):
                page.locator(f'[data-tab="{panel}"]').click()
                assert page.locator(f"#{panel}.active").is_visible()
                total += inspect(page, width, panel, "initial")
                if panel == "d2":
                    for dur in (15, 60, 120, 30):
                        page.locator(f'[data-dur="{dur}"]').click()
                        assert str(dur * 3) in page.locator("#bAsr").inner_text()
                        total += inspect(page, width, panel, dur)
                if panel == "d3":
                    for name in (
                        "none",
                        "vlog",
                        "event",
                        "interview",
                        "product",
                        "highlight",
                    ):
                        page.locator(f'[data-skill="{name}"]').click()
                        assert page.locator("#skEngine").inner_text()
                        total += inspect(page, width, panel, name)
                if panel == "d4":
                    for mode in ("missing", "http", "stdio"):
                        page.locator(f'[data-uistate="{mode}"]').click()
                        server = json.loads(page.locator("#uiJson").inner_text())[
                            "mcpServers"
                        ]["bgxiong-manduo"]
                        assert ("url" in server) == (mode == "http")
                        total += inspect(page, width, panel, mode)
                    for prof in ("standard", "full", "lite"):
                        page.locator(f'[data-prof="{prof}"]').click()
                        assert prof in page.locator("#uiJson").inner_text()
                    page.locator('[onclick="addDemoDir()"]').click()
                    assert "Vlog2026" in page.locator("#uiJson").inner_text()
                    total += inspect(page, width, panel, "addDir")
                    page.locator(".md-close").click()
                    assert not page.locator(".md-dialog").is_visible()
                    page.locator(".md-header-mock button").click()
                    assert page.locator(".md-dialog").is_visible()
                    for button in page.locator(".md-foot button").all():
                        button.click()
                        assert page.locator("#uiToast").inner_text()
                page.screenshot(path=OUT / f"{width}-{panel}.png", full_page=True)
            page.close()
        print("overflow", total, "errors", errors)
        assert total == 0 and not errors
        browser.close()


if __name__ == "__main__":
    main()
