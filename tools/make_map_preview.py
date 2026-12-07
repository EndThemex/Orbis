#!/usr/bin/env python3
"""把武汉路线 JSON 生成带真实底图的交互预览页。

左侧整条路线，右侧 466px 圆屏模拟视图沿路线移动，用来核对路线与地图叠加效果。
底图走 OSM 标准瓦片（仅预览用，不做批量下载）；实际设备仍用 PBF 预渲染的 RGB565 块。
"""

import json
import os

DIR = os.path.join(os.path.dirname(__file__), "..", "docs", "map")


def load(name):
    path = os.path.join(DIR, name)
    with open(path, encoding="utf-8") as f:
        d = json.load(f)
    d["path"] = [
        [p[0] / 1e6, p[1] / 1e6] for p in d["points_microdeg"]
    ]
    return d


HTML = r"""<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Orbis 离线导航 · 武汉路线预览</title>
<link rel="stylesheet" href="preview_assets/leaflet.css">
<style>
  body{margin:0;background:#111;color:#eee;font:14px/1.6 -apple-system,"Segoe UI",sans-serif}
  header{padding:10px 16px;background:#1b1b1b;border-bottom:1px solid #333;display:flex;gap:18px;align-items:center;flex-wrap:wrap}
  header b{font-size:15px;font-weight:600}
  button,select{background:#2b2b2b;color:#eee;border:1px solid #555;border-radius:6px;padding:5px 10px;font:inherit;cursor:pointer}
  button:hover{background:#3a3a3a}
  main{display:flex;gap:16px;padding:16px;align-items:flex-start}
  #overview{height:660px;flex:1;border-radius:10px;border:1px solid #444}
  #side{width:500px;display:flex;flex-direction:column;align-items:center;gap:10px}
  #device{width:466px;height:466px;border-radius:50%;overflow:hidden;border:6px solid #333;box-shadow:0 0 0 1px #555;position:relative;background:#000}
  #hud{position:absolute;left:0;right:0;bottom:54px;text-align:center;pointer-events:none;text-shadow:0 1px 3px #000;font-size:13px}
  #hud .turn{font-size:22px;font-weight:600;color:#ffd166}
  #hud .meta{color:#bbb}
  .note{color:#999;font-size:12px;max-width:466px}
  .leaflet-container{background:#000}
  .leaflet-control-attribution{font-size:10px!important;background:rgba(0,0,0,.6)!important;color:#bbb!important}
  .leaflet-control-attribution a{color:#8cf!important}
</style>
</head>
<body>
<header>
  <b>Orbis · 武汉路线</b>
  <label>数据源 <select id="src"><option value="local">本地 OSRM（湖北 PBF）</option><option value="public">OSRM 公网</option></select></label>
  <button id="play">播放</button>
  <button id="reset">复位</button>
  <span id="stat"></span>
</header>
<main>
  <div id="overview"></div>
  <div id="side">
    <div id="device"><div id="hud"><div class="turn" id="turn">—</div><div class="meta" id="meta"></div></div></div>
    <div class="note">右侧为 466×466 圆屏模拟，按路线几何位置移动。真机上线后由 GPS 驱动同一套坐标换算；底图将是 SD 卡中预渲染的 RGB565 块，而不是在线瓦片。</div>
  </div>
</main>
<script src="preview_assets/leaflet.js"></script>
<script>
const DATA = __DATA__;
const tiles = L.tileLayer('preview_tiles/{z}/{x}/{y}.png', {
  minZoom:14, maxZoom:16, attribution:'© OpenStreetMap contributors, tiles © OpenStreetMap France'});
const overview = L.map('overview', {layers:[tiles]}).fitBounds(L.latLngBounds(DATA.local.path));
const device = L.map('device', {zoomControl:false, attributionControl:false, layers:[tiles]}).setView(DATA.local.path[0], 16);

let src='local', layers={}, moving=false, t0=0, raf=0;
function draw(){
  Object.values(layers).forEach(g=>{overview.removeLayer(g); device.removeLayer(g)});
  layers={};
  for (const k of ['local','public']){
    const d=DATA[k];
    layers[k]={};
    layers[k].overview=L.polyline(d.path,{color:k==='local'?'#ff5252':'#64b5f6',weight:3,opacity:.85}).addTo(overview);
    layers[k].device=L.polyline(d.path,{color:'#ff5252',weight:4,opacity:.9}).addTo(device);
  }
  layers[src].overview.bringToFront();
  const d=DATA[src];
  L.circleMarker(d.path[0],{radius:7,color:'#fff',fillColor:'#00e5ff',fillOpacity:1}).addTo(overview);
  L.circleMarker(d.path[d.path.length-1],{radius:7,color:'#fff',fillColor:'#ff5252',fillOpacity:1}).addTo(overview);
  d.steps.forEach(s=>{
    if(s.code===0||s.code===1) return;
    const p=d.path[s.point_index];
    if(p) L.circleMarker(p,{radius:4,color:'#ffd166',weight:2,fillOpacity:0}).bindTooltip(s.hint+' · '+s.name,{direction:'top'}).addTo(overview);
  });
  overview.fitBounds(L.latLngBounds(d.path),{padding:[30,30]});
  document.getElementById('stat').textContent =
    (d.source.indexOf('localhost')>=0?'本地':'公网')+' · '+(d.distance_m/1000).toFixed(2)+' km · '+d.point_count+' 点 · '+d.steps.length+' 转向 · '+d.summary;
  reset();
}
function cum(d){
  const c=[0];
  for(let i=1;i<d.path.length;i++){
    const a=d.path[i-1],b=d.path[i],la=(a[0]+b[0])/2*Math.PI/180;
    c.push(c[i-1]+Math.hypot((b[0]-a[0])*111320,(b[1]-a[1])*111320*Math.cos(la)));
  }
  return c;
}
let marker=null, cums=null, progress=0;
function place(p){
  if(!marker) marker=L.circleMarker(p,{radius:9,color:'#fff',fillColor:'#00e5ff',fillOpacity:1,weight:2}).addTo(device);
  else marker.setLatLng(p);
  device.panTo(p,{animate:false});
}
function reset(){
  cancelAnimationFrame(raf); moving=false; progress=0;
  const d=DATA[src]; cums=cum(d); place(d.path[0]);
  document.getElementById('play').textContent='播放';
  document.getElementById('turn').textContent='—';
  document.getElementById('meta').textContent='起点 · 点击播放沿路线移动';
}
function tick(ts){
  if(!moving) return;
  if(!t0) t0=ts;
  const d=DATA[src];
  progress=Math.min(1,(ts-t0)/(d.duration_s*1000));
  const target=progress*cums[cums.length-1];
  let i=0; while(i<cums.length-1 && cums[i+1]<target) i++;
  const p=d.path[i]; place(p);
  let next=d.steps.find(s=>cums[Math.min(s.point_index,cums.length-1)]>=target&&s.code!==0&&s.code!==1);
  document.getElementById('turn').textContent=next?(next.hint+'  '+(next.name||'')):'沿当前道路行驶';
  const a=d.path[Math.max(0,i-1)], b=d.path[Math.min(d.path.length-1,i+1)];
  let brg=Math.atan2((b[1]-a[1])*Math.cos((a[0]+b[0])/2*Math.PI/180),b[0]-a[0])*180/Math.PI;
  if(brg<0) brg+=360;
  document.getElementById('meta').textContent=
    (target/1000).toFixed(2)+' / '+(cums[cums.length-1]/1000).toFixed(2)+' km · '+
    (d.distance_m/d.duration_s*3.6).toFixed(0)+' km/h · 航向 '+brg.toFixed(0)+'°';
  if(progress<1) raf=requestAnimationFrame(tick);
  else {moving=false; document.getElementById('play').textContent='重播';}
}
document.getElementById('src').onchange=e=>{src=e.target.value; draw()};
document.getElementById('play').onclick=()=>{
  if(moving){cancelAnimationFrame(raf);moving=false;document.getElementById('play').textContent='继续';return}
  if(progress>=1){reset()}
  moving=true;t0=0;
  document.getElementById('play').textContent='暂停';
  raf=requestAnimationFrame(tick);
};
document.getElementById('reset').onclick=reset;
draw();
</script>
</body>
</html>
"""


def main():
    data = {"local": load("wuhan_local_route.json"), "public": load("wuhan_route.json")}
    out = os.path.join(DIR, "wuhan_map_preview.html")
    with open(out, "w", encoding="utf-8") as f:
        f.write(HTML.replace("__DATA__", json.dumps(data, ensure_ascii=False)))
    print(out)


if __name__ == "__main__":
    main()
