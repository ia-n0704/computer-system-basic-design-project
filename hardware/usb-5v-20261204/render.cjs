const path = require('path');
const fs = require('fs');
const { chromium } = require('playwright');
(async () => {
  const browser = await chromium.launch({headless:true});
  try {
    const page = await browser.newPage({viewport:{width:1800,height:1273},deviceScaleFactor:1.5});
    await page.goto('file://' + path.join(__dirname,'schematic.html'));
    await page.evaluate(() => document.fonts.ready);
    const overflow = await page.evaluate(() => [...document.querySelectorAll('svg text')].flatMap(e => {
      const b=e.getBBox();
      return b.x<0 || b.y<0 || b.x+b.width>1800 || b.y+b.height>1273 ? [{text:e.textContent,bounds:[b.x,b.y,b.width,b.height]}] : [];
    }));
    if(overflow.length) throw new Error('Text outside page: '+JSON.stringify(overflow));
    const names=['01-microphones','02-led-power','03-connections-parts'];
    for(let i=0;i<3;i++) await page.locator('#sheet'+(i+1)).screenshot({path:path.join(__dirname,names[i]+'.png')});
    await page.pdf({path:path.join(__dirname,'sound-compass-usb-5v-wiring.pdf'),format:'A3',landscape:true,printBackground:true,preferCSSPageSize:true});
    fs.writeFileSync(path.join(__dirname,'render-check.json'),JSON.stringify({sheets:3,textOutsidePage:overflow,pdf:'sound-compass-usb-5v-wiring.pdf'},null,2)+'\n');
    console.log('Rendered 3 PNG sheets and vector A3 PDF. No text extends outside a page.');
  } finally { await browser.close(); }
})().catch(e=>{console.error(e);process.exit(1);});
