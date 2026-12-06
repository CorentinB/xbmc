/* SPDX-License-Identifier: GPL-2.0-or-later */
'use strict';

function connectVideoAnalyzer(api, visible, translate, preview, selection) {
  const byId = id => document.getElementById(id);
  const panel = byId('video-analyzer');
  if (!panel) return;
  const dock = panel.parentElement;
  const toggle = byId('analyzer-toggle');
  const status = byId('analyzer-status');
  const graph = byId('analyzer-scope');
  const histogramScale = byId('analyzer-histogram-scale');
  const scopeDomain = byId('analyzer-domain');
  const waveformView = byId('waveform-view');
  const waveformLegend = byId('analyzer-waveform-legend');
  const scopeUnit = byId('analyzer-scope-unit');
  const scopePeaks = {waveform:1000, histogram:1000};
  const traceColours = ['#ff564a','#5af386','#6999ff'];
  const sdrLevels = Float32Array.from({length:1024},(_,code)=>{
    // Reproject measured luminance to the 100-nit BT.1886 reference signal.
    const p=(code/1023)**(32/2523);
    const linear=(Math.max(0,p-3424/4096)/(2413/128-2392/128*p))**(16384/2610);
    return Math.min(1,(100*linear)**(1/2.4));
  });
  const density = document.createElement('canvas');
  density.width = 64;
  const densityContext = density.getContext('2d');
  const sidebar = byId('analyzer-sidebar');
  const stage = dock.querySelector('.onscreen-stage');
  const comparison = dock.querySelector('.onscreen-comparison');
  const signalInfo = byId('onscreen-info');
  const viewButtons = comparison.querySelector('.compare');
  const referenceButtons = comparison.querySelector('.comparison-switch');
  const referenceSlots = referenceButtons.querySelector('.comparison-slots');
  const referenceTrigger = byId('compare-reference-trigger');
  const referenceMenu = byId('compare-reference-menu');
  const timeline = byId('analyzer-history');
  const overlay = byId('analyzer-overlay');
  const maskButtons = [byId('analyzer-highlight-mask'),byId('analyzer-shadow-mask')];
  let clipping = null;
  let maskTime = 0;
  const freeze = byId('analyzer-freeze');
  const live = byId('analyzer-live');
  const resize = new ResizeObserver(draw);
  resize.observe(graph);
  resize.observe(timeline);

  let running = false, frozen = false, detached = false, pending = false;
  let mode = 'waveform', domain = 'output', last = {};
  let sequence = '0', context = '', selectionKey = '', points = [], queue = [];
  let timer = 0, animation = 0, epoch = 0, nextDraw = 0;
  const colours = {source:'#a9d7f3', output:'#79e3a0', grid:'#364044', text:'#b1bec5'};
  const nits = value => value >= 0 ? new Intl.NumberFormat(undefined,{maximumFractionDigits:value<1?2:0}).format(value) : '—';

  function viewport(canvas) {
    const {width,height} = canvas.getBoundingClientRect();
    if (!width || !height) return null;
    const px = window.devicePixelRatio || 1;
    const pixelWidth = Math.round(width * px), pixelHeight = Math.round(height * px);
    if (canvas.width !== pixelWidth) canvas.width = pixelWidth;
    if (canvas.height !== pixelHeight) canvas.height = pixelHeight;
    const ctx = canvas.getContext('2d');
    ctx.setTransform(px,0,0,px,0,0);
    ctx.clearRect(0,0,width,height);
    ctx.font = '11px system-ui,sans-serif';
    ctx.fillStyle = colours.text;
    return {ctx,left:36,right:width-9,top:8,bottom:height-16};
  }

  function grid(plot,label,y) {
    const {ctx,left,right} = plot;
    ctx.strokeStyle = colours.grid;
    ctx.beginPath(); ctx.moveTo(left,y); ctx.lineTo(right,y); ctx.stroke();
    ctx.fillStyle = colours.text; ctx.textAlign = 'right'; ctx.fillText(label,left-5,y+3);
  }

  function setStatus(message) {
    status.textContent = message ? translate(message) : '';
    status.hidden = !message;
  }

  function pqSignal(nits) {
    const p = (nits / 10000) ** (2610 / 16384);
    return ((3424 / 4096 + 2413 / 128 * p) / (1 + 2392 / 128 * p)) ** (2523 / 32);
  }

  function drawDensity(plot, bins, width, left, limit, colour) {
    const rows = bins.length / density.width;
    if (!rows) return;
    if (density.height !== rows) density.height = rows;
    const image = densityContext.createImageData(density.width,rows);
    for (let i=0; i<bins.length; ++i) {
      if (!bins[i]) continue;
      const j = ((rows-1-Math.floor(i/density.width))*density.width + i%density.width)*4;
      image.data.set(colour,j);
      image.data[j+3] = Math.min(236,Math.round(46*Math.sqrt(bins[i])));
    }
    densityContext.putImageData(image,0,0);
    plot.ctx.drawImage(density,0,rows*(1-limit),density.width,rows*limit,
                      left,plot.top,width,plot.bottom-plot.top);
  }

  function signal() {
    return preview().signals?.[domain];
  }

  function drawRgbTrace(plot, raster, columns, channel, start, width, limit, sdr, lumaWeights) {
    const {ctx,top,bottom} = plot;
    const px=window.devicePixelRatio || 1;
    const rows=Math.max(2,Math.round((bottom-top)*px));
    const hits=new Uint16Array(columns*rows);
    for(let i=0;i<raster.byteLength/4;++i){
      const packed=raster.getUint32(i*4,true);
      if(!packed)continue;
      const code=packed-1;
      const level=channel<0 ? lumaWeights[0]*sdrLevels[code&1023]+
        lumaWeights[1]*sdrLevels[(code>>10)&1023]+lumaWeights[2]*sdrLevels[code>>20] :
        sdr ? sdrLevels[(code>>(10*channel))&1023] : ((code>>(10*channel))&1023)/1023;
      if(level>limit)continue;
      const row=Math.min(rows-1,Math.round((1-level/limit)*(rows-1)));
      ++hits[row*columns+i%columns];
    }
    const step=width/columns;
    const pointWidth=Math.max(1/px,step);
    const alpha=ctx.globalAlpha;
    ctx.fillStyle=channel<0?'#d4e5e9':traceColours[channel];
    for(let i=0;i<hits.length;++i){
      if(!hits[i])continue;
      ctx.globalAlpha=alpha*Math.min(.96,.54+.19*Math.log2(hits[i]));
      const x=Math.round((start+i%columns*step+(step-pointWidth)/2)*px)/px;
      ctx.fillRect(x,top+Math.floor(i/columns)/px,pointWidth,1/px);
    }
    ctx.globalAlpha=alpha;
  }

  function drawWaveform(plot, sdr, gamut) {
    const {ctx,left,right,top,bottom} = plot;
    const width=right-left;
    const peak=Number(histogramScale.value);
    const limit=sdr?1:Math.round(pqSignal(peak)*1023)/1023;
    ctx.fillStyle='#101517';
    ctx.fillRect(left,top,width,bottom-top);
    if(sdr){
      for(const level of [0,25,50,75,100])grid(plot,String(level),bottom-(bottom-top)*level/100);
    }else{
      const y=value=>bottom-(bottom-top)*pqSignal(value)/pqSignal(peak);
      grid(plot,nits(peak),top);
      let lastY=top;
      for(const tick of [10000,4000,2000,1000,400,200,100,20,1,.1,0]){
        if(tick>=peak || y(tick)-lastY<15 || (tick && bottom-y(tick)<15))continue;
        lastY=y(tick);
        grid(plot,nits(tick),lastY);
      }
    }
    const scope=last[domain];
    const view=waveformView.value;
    const raster=scope?.rgbSamples ? new DataView(Uint8Array.from(
      atob(scope.rgbSamples),char=>char.charCodeAt(0)).buffer) : null;
    const columns=scope?.rgbWidth;
    const usable=raster && columns>0 && raster.byteLength%(4*columns)===0;
    ctx.save();
    ctx.beginPath();
    ctx.rect(left,top,width,bottom-top+1);
    ctx.clip();
    if(view==='luma'){
      if(sdr && usable){
        const weights=gamut==='BT.2020'?[.2627,.678,.0593]:[.2126,.7152,.0722];
        drawRgbTrace(plot,raster,columns,-1,left,width,limit,sdr,weights);
      }else if(!sdr && scope?.waveform){
        drawDensity(plot,scope.waveform,width,left,limit,[212,229,233]);
      }
    }else if(view==='parade'){
      const gap=8,channelWidth=(width-2*gap)/3;
      for(let channel=0;channel<3;++channel){
        const start=left+channel*(channelWidth+gap);
        if(usable)drawRgbTrace(plot,raster,columns,channel,start,channelWidth,limit,sdr);
        if(channel){
          ctx.strokeStyle='#4b595e';
          ctx.beginPath();
          ctx.moveTo(start-gap/2,top);
          ctx.lineTo(start-gap/2,bottom);
          ctx.stroke();
        }
      }
    }else if(usable){
      ctx.globalCompositeOperation='lighter';
      ctx.globalAlpha=.6;
      for(let channel=0;channel<3;++channel)
        drawRgbTrace(plot,raster,columns,channel,left,width,limit,sdr);
    }
    ctx.restore();

    if(view==='parade'){
      const gap=8,channelWidth=(width-2*gap)/3;
      ctx.textAlign='center';
      for(const [channel,letter] of ['R','G','B'].entries()){
        ctx.fillStyle=traceColours[channel];
        ctx.fillText(letter,left+channel*(channelWidth+gap)+channelWidth/2,bottom+13);
      }
    }else{
      ctx.fillStyle=colours.text;
      ctx.textAlign='left';ctx.fillText('0%',left,bottom+13);
      ctx.textAlign='right';ctx.fillText('100%',right,bottom+13);
    }
  }

  function drawScope() {
    const plot = viewport(graph);
    if (!plot) return;
    const {ctx,left,right,top,bottom} = plot;
    const width = right-left, height = bottom-top;
    if (mode === 'waveform') {
      const current=signal();
      const sdr=current?.format==='SDR';
      scopeUnit.textContent=sdr?'IRE':'nits';
      scopeUnit.title=sdr?translate('SDR reference · 100 IRE at 100 nits (BT.1886)'):'';
      histogramScale.hidden=sdr;
      drawWaveform(plot,sdr,current?.gamut);
      return;
    }

    scopeUnit.textContent='nits / %';
    scopeUnit.title=translate('Luminance in nits · percentage of sampled pixels');
    histogramScale.hidden=false;
    const traces = [last.input?.histogram,last.output?.histogram].map(bins=>{
      if(!bins) return [];
      const sum = bins.reduce((a,b)=>a+Number(b),0);
      return bins.map(n=>sum?100*n/sum:0);
    });
    const peak = Number(histogramScale.value);
    // Bin 0 is signal black. The 63 positive bins cover 0.001 to 10,000 nits in log space.
    const position = value => value === 0 ? 0 : 1 + 63 * (Math.log10(Math.max(.001,value)) + 3) / 7;
    const limit = position(peak);
    const toX = value => left + width * value / limit;
    const binsVisible = Math.ceil(limit - .5) + 1;
    const visible = traces.flatMap(bins => bins.slice(0,binsVisible));
    const maximum = Math.max(10,Math.ceil(Math.max(...visible)/10)*10);
    const outputLimit=last.output?.limit,limitColour='#ff9a97';
    const limitX=outputLimit>0 && outputLimit<peak ? toX(position(outputLimit)) : right;
    if(limitX<right){
      ctx.fillStyle='#ff777514';
      ctx.fillRect(limitX,top,right-limitX,height);
    }
    for (const level of [0,maximum/2,maximum]) grid(plot,level+'%',bottom-height*level/maximum);
    ctx.save();
    ctx.beginPath(); ctx.rect(left,top-1,width,height+2); ctx.clip();
    for (const [index,bins] of traces.entries()) {
      const curve=new Path2D();
      ctx.strokeStyle=index===0?colours.source:colours.output;
      bins.slice(0,binsVisible).forEach((value,i)=>
        curve.lineTo(toX(i===0?0:i+.5),bottom-height*value/maximum));
      ctx.stroke(curve);
      if(index===1 && limitX<right && last.output.peak>outputLimit){
        ctx.save();
        ctx.beginPath();ctx.rect(limitX,top,right-limitX,height+1);ctx.clip();
        ctx.strokeStyle=limitColour;
        ctx.stroke(curve);
        ctx.restore();
      }
    }
    const marks=[
      ['Input peak',last.input?.peak,colours.source],
      ['Output peak',last.output?.peak,colours.output],
      ['Output limit',outputLimit,limitColour]
    ];
    marks.forEach(([,value,colour])=>{
      if(!Number.isFinite(value)||value<0)return;
      const x=Math.min(right-.5,Math.max(left+.5,toX(position(value))));
      ctx.strokeStyle=colour;ctx.globalAlpha=.72;ctx.setLineDash([3,3]);
      ctx.beginPath();ctx.moveTo(x,top);ctx.lineTo(x,bottom);ctx.stroke();
    });
    ctx.restore();
    for(const [index,[name,value,colour]] of marks.entries()){
      if(!Number.isFinite(value)||value<0)continue;
      const label=translate(name)+' '+nits(value)+' nits'+(value>peak?' ›':'');
      const width=ctx.measureText(label).width+8;
      const x=Math.max(left+2,Math.min(right-width-2,toX(position(value))+4));
      const y=top+13+index*14;
      ctx.fillStyle='#151a1e';
      ctx.fillRect(x,y-10,width,13);
      ctx.fillStyle=colour;ctx.textAlign='left';
      ctx.fillText(label,x+4,y);
    }
    ctx.fillStyle = colours.text;
    const ticks = [0,.01,1,100].filter(value => value < peak);
    for (const value of [...ticks,peak]) {
      const x = toX(position(value));
      if (value !== peak && value > 0 && right - x < 42) continue;
      ctx.textAlign = value === 0 ? 'left' : value === peak ? 'right' : 'center';
      ctx.fillText(nits(value),x,bottom+13);
    }
  }

  function drawHistory() {
    const plot = viewport(timeline);
    if (!plot) return;
    const {ctx,left,right,top,bottom} = plot;
    const horizon = 5, height = bottom-top, width = right-left;
    const end = points.at(-1)?.seconds;
    const limit = Number(byId('analyzer-scale').value);
    const x = t => right - (end-t)*width/horizon;
    const y = n => bottom - Math.min(1,n/limit)*height;
    [0,limit/2,limit].forEach(value=>grid(plot,nits(value),y(value)));
    ctx.fillStyle=colours.text;ctx.textAlign='center';
    for(let i=0;i<=horizon;i++){
      ctx.textAlign=i===0?'right':i===horizon?'left':'center';
      ctx.fillText(i?'−'+i+'s':translate('Now'),right-i*width/horizon,bottom+13);
    }
    if (!Number.isFinite(end)) return;

    ctx.save();ctx.beginPath();ctx.rect(left,top,width,height);ctx.clip();
    const shown=points.filter(p=>end-p.seconds<=horizon);
    const sourceField='peak';
    for(const [field,colour] of [[sourceField,colours.source],['dtm',colours.output]]) {
      ctx.beginPath();ctx.strokeStyle=colour;
      let previous=null;
      for(const point of shown){
        if(point[field]<0) {
          if(field===sourceField){
            ctx.fillStyle='#adbec54d';
            ctx.fillRect(x(point.seconds)-1,top,2,height);
          }
          previous=null; continue;
        }
        const adjacent=previous && BigInt(point.picture)===BigInt(previous.picture)+1n;
        if(adjacent) ctx.lineTo(x(point.seconds),y(point[field]));
        else ctx.moveTo(x(point.seconds),y(point[field]));
        previous=point;
      }
      ctx.stroke();
    }
    ctx.restore();
  }

  function drawMask() {
    const {frame,picture,bars,show} = preview();
    const matching = show && clipping && clipping.picture===frame.picture &&
      clipping.key===[frame.generation,frame.stream,frame.selectionRevision,frame.id,frame.profileRevision].join(':');
    const active = maskButtons.map(b=>b.getAttribute('aria-pressed')==='true');
    overlay.hidden = !matching || !active.some(Boolean);
    byId('analyzer-highlight-percent').textContent=matching && clipping.valid
      ? (100*clipping.highlights/clipping.valid).toFixed(2)+'%' : '—';
    byId('analyzer-shadow-percent').textContent=matching && clipping.valid
      ? (100*clipping.shadows/clipping.valid).toFixed(2)+'%' : '—';
    if(overlay.hidden || !picture.naturalHeight) return;
    const rect=picture.getBoundingClientRect();
    const parent=picture.parentElement.getBoundingClientRect();
    const scale=rect.height/picture.naturalHeight;
    overlay.style.top=(rect.top-parent.top+bars*scale)+'px';
    overlay.style.height=((picture.naturalHeight-bars*2)*scale)+'px';
    overlay.width=clipping.width;
    overlay.height=clipping.height;
    const ctx=overlay.getContext('2d');
    ctx.clearRect(0,0,overlay.width,overlay.height);
    for(let i=0;i<clipping.cells.length;i++){
      const index=Number(clipping.cells[i])-1;
      if(index<0 || !active[index]) continue;
      ctx.fillStyle=index===0?'#ff646ebb':'#699affbb';
      ctx.fillRect(i%overlay.width,Math.floor(i/overlay.width),1,1);
    }
  }

  function draw() {
    if (!running) return;
    drawScope();
    drawHistory();
    for(const key of ['input','output']) {
      byId('analyzer-'+key+'-peak').textContent=nits(last[key]?.peak);
      byId('analyzer-'+key+'-mean').textContent=nits(last[key]?.mean);
    }
    drawMask();
  }

  function animate(now) {
    if (!running || frozen) return;
    if (queue.length && now >= nextDraw) {
      const point=queue.shift();
      const lastPoint=points.at(-1);
      if(lastPoint && point.seconds<lastPoint.seconds) points=[];
      points.push(point);
      while(points.length>360) points.shift();
      nextDraw=queue.length ? Math.max(now-16,nextDraw)+Math.max(10,Math.min(42,(queue[0].seconds-point.seconds)*1000)) : 0;
      drawHistory();
    }
    animation=requestAnimationFrame(animate);
  }

  function reset() {
    sequence='0'; context=''; points=[]; queue=[]; last={}; clipping=null;maskTime=0;nextDraw=0;
  }

  function resume() {
    if(!frozen)return;
    frozen=false;
    live.setAttribute('aria-pressed','true');
    freeze.setAttribute('aria-pressed','false');
    animation=requestAnimationFrame(animate);
  }

  function syncSelection() {
    if(!running)return null;
    const choice=selection();
    if(choice.key===selectionKey)return choice;
    selectionKey=choice.key;
    ++epoch;
    reset();
    resume();
    freeze.disabled=!choice.matches;
    setStatus(choice.reason || 'Waiting for signal measurements');
    draw();
    return choice;
  }

  async function poll() {
    if (!running || document.hidden || !visible()) return;
    const choice=syncSelection();
    if (!choice.matches || frozen || pending) return;
    pending=true;
    const token=epoch;
    try {
      const {frame,show}=preview();
      const requestMask=show && frame?.picture && performance.now()-maskTime>260;
      if(requestMask) maskTime=performance.now();
      const rgb = mode==='waveform' &&
        (waveformView.value!=='luma' || signal()?.format==='SDR') ? domain : null;
      const result=await api('videoAnalyzer',{seq:sequence,
        ...(requestMask ? {picture:frame.picture} : {}),
        ...(rgb ? {rgb} : {})});
      if(token!==epoch || !running || frozen || !choice.matches(result)) return;
      const key=[result.generation,result.stream,result.selectionRevision,result.id,result.profileRevision].join(':');
      if(key!==context){reset();context=key;}
      sequence=result.seq;
      if(result.clipping)clipping={...result.clipping,key};
      if(result.history.length){
        queue.push(...result.history);
        if(queue.length>24) points.push(...queue.splice(0,queue.length-6));
        while(points.length>360) points.shift();
      }
      if(result.input || result.output || result.history.length) last={input:result.input,output:result.output};
      setStatus(last[domain] ? (rgb === domain && !last[domain].rgbSamples
        ? 'Waiting for RGB measurements' : choice.reason) : 'Waiting for signal measurements');
      draw();
    } catch (error) {
      if(token===epoch) setStatus('Analysis unavailable');
    } finally {pending=false;}
  }

  function setDocked(value) {
    dock.classList.toggle('analyzer-docked',value);
    sidebar.hidden=!value;
    if(value){
      sidebar.append(signalInfo,viewButtons,referenceButtons);
      referenceMenu.append(referenceSlots);
      referenceTrigger.hidden=false;
    } else {
      if(referenceMenu.matches(':popover-open'))referenceMenu.hidePopover();
      referenceTrigger.hidden=true;
      referenceButtons.append(referenceSlots);
      stage.prepend(signalInfo);
      comparison.append(viewButtons,referenceButtons);
    }
  }

  function open(value) {
    ++epoch;
    running=value;
    panel.hidden=!value;
    setDocked(value);
    toggle.setAttribute('aria-pressed',String(value));
    clearInterval(timer);cancelAnimationFrame(animation);
    if(!value) {
      reset();overlay.hidden=true;
      panel.classList.remove('detached');
      if(detached) dock.append(panel);
      detached=false;
      byId('analyzer-detach').setAttribute('aria-pressed','false');
      return;
    }
    reset();
    selectionKey='';
    setStatus('');
    frozen=false;
    live.setAttribute('aria-pressed','true');
    freeze.setAttribute('aria-pressed','false');
    draw();
    poll();
    timer=setInterval(poll,120);
    animation=requestAnimationFrame(animate);
  }

  toggle.onclick=()=>open(!running);
  byId('analyzer-close').onclick=()=>{open(false);toggle.focus();};
  byId('analyzer-detach').onclick=()=>{
    detached=!detached;
    (detached?document.body:dock).append(panel);
    panel.classList.toggle('detached',detached);
    setDocked(!detached);
    byId('analyzer-detach').setAttribute('aria-pressed',String(detached));
    byId('analyzer-detach').focus();
    draw();
  };
  freeze.onclick=async ()=>{
    const choice=syncSelection();
    const {frame,show}=preview();
    if(frozen || !show || !choice?.matches?.(frame))return;
    const token=++epoch;
    frozen=true;
    if(queue.length) points.push(...queue.splice(0));
    if(show && frame?.picture)
      points=points.filter(p=>BigInt(p.picture)<=BigInt(frame.picture));
    cancelAnimationFrame(animation);
    live.setAttribute('aria-pressed','false'); freeze.setAttribute('aria-pressed','true');
    setStatus('Frozen');
    last={};
    clipping=null;
    draw();
    try {
      const match=await api('videoAnalyzer',{seq:sequence,picture:frame.picture,freeze:true});
      if(token!==epoch || !choice.matches(match)) return;
      const key=[match.generation,match.stream,match.selectionRevision,match.id,match.profileRevision].join(':');
      if(key!==[frame.generation,frame.stream,frame.selectionRevision,frame.id,frame.profileRevision].join(':'))return;
      last={input:match.input,output:match.output};
      if(match.clipping)clipping={...match.clipping,key};
      draw();
    } catch (error) {
      if(token===epoch)setStatus('Frozen · no matching measurement');
    }
  };
  live.onclick=()=>{
    if(!frozen) return;
    ++epoch;reset();resume();poll();
  };
  function updateScope() {
    waveformLegend.querySelector('.luma-key').hidden=mode!=='waveform' || waveformView.value!=='luma';
    for(const key of waveformLegend.querySelectorAll('.red-key,.green-key,.blue-key'))
      key.hidden=mode!=='waveform' || waveformView.value==='luma';
    for(const key of waveformLegend.querySelectorAll('.source-key,.dynamic-key'))
      key.hidden=mode!=='histogram';
    draw();
    poll();
  }

  scopeDomain.onchange=event=>{domain=event.target.value;updateScope();};
  waveformView.onchange=updateScope;
  histogramScale.onchange=event=>{scopePeaks[mode]=event.target.value;draw();};
  byId('analyzer-scale').onchange=draw;
  for(const name of ['waveform','histogram']) {
    byId('analyzer-'+name).onclick=()=>{
      mode=name;
      scopeDomain.hidden = mode === 'histogram';
      waveformView.hidden = mode === 'histogram';
      histogramScale.value = scopePeaks[mode];
      for(const other of ['waveform','histogram'])
        byId('analyzer-'+other).setAttribute('aria-pressed',String(other===mode));
      updateScope();
    };
  }
  for(const button of maskButtons)button.onclick=()=>{
    button.setAttribute('aria-pressed',String(button.getAttribute('aria-pressed')!=='true'));
    drawMask();
  };
  return {close:()=>open(false),syncSelection,holdsPreview:()=>running&&frozen&&visible(),
          refreshMask:()=>{if(running)drawMask();}};
}