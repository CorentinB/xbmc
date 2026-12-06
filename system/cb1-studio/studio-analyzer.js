/* SPDX-License-Identifier: GPL-2.0-or-later */
'use strict';

function connectVideoAnalyzer(api, visible, translate, preview) {
  const byId = id => document.getElementById(id);
  const panel = byId('video-analyzer');
  if (!panel) return;
  const dock = panel.parentElement;
  const toggle = byId('analyzer-toggle');
  const status = byId('analyzer-status');
  const graph = byId('analyzer-scope');
  const histogramScale = byId('analyzer-histogram-scale');
  const scopeDomain = byId('analyzer-domain');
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
  let sequence = '0', context = '', points = [], queue = [];
  let previousDrops = null, previousSkips = null, drops = 0, skips = 0;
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

  function drawScope() {
    const plot = viewport(graph);
    if (!plot) return;
    const {ctx,left,right,top,bottom} = plot;
    const width = right-left, height = bottom-top;
    if (mode === 'waveform') {
      const scope = last[domain];
      if (!scope?.waveform) return;
      const rowWidth = width/64, rowHeight = height/40;
      for (const [label,unit] of [['0',0],['0.1',2/7],['10',4/7],['1,000',6/7]]) {
        grid(plot,label,bottom-height*unit);
      }
      ctx.fillStyle = domain==='input' ? colours.source : colours.output;
      for (let i=0;i<scope.waveform.length;++i) {
        const count = scope.waveform[i];
        if (!count) continue;
        ctx.globalAlpha=Math.min(.94,Math.sqrt(count)*.18);
        ctx.fillRect(left+(i%64)*rowWidth,bottom-(Math.floor(i/64)+1)*rowHeight,rowWidth+.5,rowHeight+.5);
      }
      ctx.globalAlpha=1;
      ctx.fillStyle=colours.text; ctx.textAlign='left'; ctx.fillText('0%',left,bottom+13);
      ctx.textAlign='right'; ctx.fillText('100%',right,bottom+13);
      return;
    }

    const traces = [last.input?.histogram,last.output?.histogram].map(bins=>{
      if(!bins) return [];
      const sum = bins.reduce((a,b)=>a+Number(b),0);
      return bins.map(n=>sum?100*n/sum:0);
    });
    const peak = Number(histogramScale.value);
    // Bin 0 is signal black. The 63 positive bins cover 0.001 to 10,000 nits in log space.
    const position = value => value === 0 ? 0 : 1 + 63 * (Math.log10(value) + 3) / 7;
    const limit = position(peak);
    const toX = value => left + width * value / limit;
    const binsVisible = Math.ceil(limit - .5) + 1;
    const visible = traces.flatMap(bins => bins.slice(0,binsVisible));
    const maximum = Math.max(10,Math.ceil(Math.max(...visible)/10)*10);
    for (const level of [0,maximum/2,maximum]) grid(plot,level+'%',bottom-height*level/maximum);
    ctx.save();
    ctx.beginPath(); ctx.rect(left,top-1,width,height+2); ctx.clip();
    for (const [index,bins] of traces.entries()) {
      ctx.strokeStyle = index === 0 ? colours.source : colours.output;
      ctx.beginPath();
      bins.slice(0,binsVisible).forEach((value,i) =>
        ctx.lineTo(toX(i === 0 ? 0 : i + .5),bottom-height*value/maximum));
      ctx.stroke();
    }
    ctx.restore();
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
    byId('analyzer-drops').textContent=String(drops);
    byId('analyzer-skips').textContent=String(skips);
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
    sequence='0'; context=''; points=[]; queue=[]; last={}; clipping=null;maskTime=0;
    previousDrops=previousSkips=null; drops=skips=0;
  }

  async function poll() {
    if (!running || frozen || document.hidden || !visible() || pending) return;
    pending=true;
    const token=epoch;
    try {
      const {frame,show}=preview();
      const requestMask=show && frame?.picture && performance.now()-maskTime>260;
      if(requestMask) maskTime=performance.now();
      const result=await api('videoAnalyzer',requestMask ? {seq:sequence,picture:frame.picture} : {seq:sequence});
      if(token!==epoch || !running || frozen) return;
      const key=[result.generation,result.stream,result.selectionRevision,result.id,result.profileRevision].join(':');
      if(key!==context){reset();context=key;}
      sequence=result.seq;
      if(result.clipping)clipping={...result.clipping,key};
      if(previousDrops!==null && result.dropped>=previousDrops) drops+=result.dropped-previousDrops;
      if(previousSkips!==null && result.skipped>=previousSkips) skips+=result.skipped-previousSkips;
      previousDrops=result.dropped;previousSkips=result.skipped;
      if(result.history.length){
        queue.push(...result.history);
        if(queue.length>24) points.push(...queue.splice(0,queue.length-6));
        while(points.length>360) points.shift();
        last={input:result.input,output:result.output};
      }
      status.textContent=translate(last[domain]?'Sampled picture':'Waiting for signal measurements');
      draw();
    } catch (error) {
      if(token===epoch) status.textContent=translate('Analysis unavailable');
    } finally {pending=false;}
  }

  function open(value) {
    ++epoch;
    running=value;
    panel.hidden=!value;
    toggle.setAttribute('aria-pressed',String(value));
    clearInterval(timer);cancelAnimationFrame(animation);
    if(!value) {
      reset();overlay.hidden=true;
      panel.classList.remove('detached');
      if(detached) dock.append(panel);
      detached=false;
      return;
    }
    reset();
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
    byId('analyzer-detach').setAttribute('aria-pressed',String(detached));
    byId('analyzer-detach').focus();
    draw();
  };
  freeze.onclick=async ()=>{
    if(frozen) return;
    const token=++epoch;
    frozen=true;
    const {frame,show}=preview();
    if(queue.length) points.push(...queue.splice(0));
    if(show && frame?.picture)
      points=points.filter(p=>BigInt(p.picture)<=BigInt(frame.picture));
    cancelAnimationFrame(animation);
    live.setAttribute('aria-pressed','false'); freeze.setAttribute('aria-pressed','true');
    status.textContent=translate('Frozen');
    last={};
    if(!show || !frame?.picture) {draw();return;}
    clipping=null;
    draw();
    try {
      const match=await api('videoAnalyzer',{seq:sequence,picture:frame.picture,freeze:true});
      if(token!==epoch) return;
      const key=[match.generation,match.stream,match.selectionRevision,match.id,match.profileRevision].join(':');
      if(key!==[frame.generation,frame.stream,frame.selectionRevision,frame.id,frame.profileRevision].join(':'))return;
      last={input:match.input,output:match.output};
      if(match.clipping)clipping={...match.clipping,key};
      draw();
    } catch (error) {
      if(token===epoch)status.textContent=translate('Frozen · no matching measurement');
    }
  };
  live.onclick=()=>{
    if(!frozen) return;
    ++epoch; frozen=false; reset();
    live.setAttribute('aria-pressed','true'); freeze.setAttribute('aria-pressed','false');
    poll();animation=requestAnimationFrame(animate);
  };
  scopeDomain.onchange=event=>{domain=event.target.value;draw();};
  histogramScale.onchange=draw;
  byId('analyzer-scale').onchange=draw;
  for(const name of ['waveform','histogram']) {
    byId('analyzer-'+name).onclick=()=>{
      mode=name;
      scopeDomain.hidden = mode === 'histogram';
      histogramScale.hidden = mode !== 'histogram';
      for(const other of ['waveform','histogram'])
        byId('analyzer-'+other).setAttribute('aria-pressed',String(other===mode));
      draw();
    };
  }
  for(const button of maskButtons)button.onclick=()=>{
    button.setAttribute('aria-pressed',String(button.getAttribute('aria-pressed')!=='true'));
    drawMask();
  };
  return {close:()=>open(false),holdsPreview:()=>running&&frozen&&visible(),
          refreshMask:()=>{if(running)drawMask();}};
}