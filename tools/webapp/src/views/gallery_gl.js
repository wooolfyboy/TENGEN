// ---- WebGL versions of gallery scenes (core/gl.js). No WebGL - the old 2D version is drawn ----
// Each scene: shader draws the heavy part (sphere, sky, glow); HUD and labels are 2D on top.
T.galGL = (() => {
  const G = {}, GL = T.GL;
  G.on = () => GL && GL.ok;
  const progs = {};
  const prog = (k, fs) => (k in progs ? progs[k] : (progs[k] = GL.prog(fs)));
  // frame: area (x, y, w, h) in view CSS px; rendered -> onto the 2D canvas
  const run = (g, x, y, w, h, scale, k, fs, vals, clear) => {
    const P = prog(k, fs); if (!P) return false;
    GL.begin(w, h, scale, clear);
    vals.css = [w, h];
    GL.quad(P, vals);
    GL.draw(g, x, y, w, h);
    return true;
  };
  const FRAG = `uniform vec2 res; uniform vec2 css; vec2 fragCss(){ return vec2(gl_FragCoord.x, res.y-gl_FragCoord.y)/res*css; }`;

  // ---------- land map (equirectangular, 1024x512): firmware outlines + rough continents it lacks ----------
  const EXTRA = [
    // North America
    [[71,-156],[70,-145],[69,-135],[70,-125],[68,-110],[67,-98],[69,-90],[66,-85],[62,-94],[58,-94],[55,-82],[52,-79],[56,-77],[60,-78],[62,-73],[60,-65],[55,-60],[52,-56],[47,-53],[47,-60],[45,-61],[44,-66],[42,-70],[41,-72],[39,-74],[37,-76],[35,-76],[32,-81],[30,-81],[27,-80],[25,-80],[27,-82],[30,-84],[30,-89],[29,-94],[26,-97],[22,-98],[19,-96],[18,-94],[19,-91],[21,-87],[18,-88],[16,-88],[15,-84],[11,-84],[9,-79],[8,-77],[7,-78],[8,-80],[10,-85],[13,-88],[15,-93],[16,-96],[18,-103],[21,-105],[23,-106],[26,-109],[28,-112],[31,-113],[29,-114],[24,-110],[23,-110],[26,-112],[30,-115],[32,-117],[34,-120],[38,-123],[42,-124],[46,-124],[48,-125],[51,-128],[55,-131],[58,-136],[60,-145],[60,-150],[57,-157],[55,-162],[58,-158],[60,-164],[63,-166],[65,-168],[68,-166],[71,-156]],
    // Canadian archipelago (rough)
    [[73,-120],[76,-118],[78,-105],[76,-90],[74,-80],[72,-78],[70,-85],[71,-100],[73,-120]],
    [[80,-90],[83,-75],[82,-62],[79,-70],[77,-80],[80,-90]],
    // South America
    [[12,-72],[11,-64],[8,-60],[5,-52],[1,-50],[-2,-44],[-5,-36],[-8,-35],[-13,-39],[-18,-39],[-23,-42],[-25,-48],[-29,-49],[-34,-53],[-36,-57],[-39,-62],[-42,-64],[-46,-67],[-50,-69],[-54,-68],[-55,-66],[-54,-71],[-50,-75],[-45,-74],[-40,-73],[-35,-72],[-30,-71],[-25,-70],[-18,-70],[-14,-76],[-6,-81],[-2,-81],[2,-79],[6,-77],[9,-77],[11,-75],[12,-72]],
    // Greenland, Iceland
    [[83,-35],[82,-20],[77,-18],[73,-22],[70,-22],[68,-30],[65,-38],[60,-43],[61,-48],[65,-52],[69,-51],[72,-55],[76,-60],[78,-72],[81,-65],[83,-35]],
    [[66,-23],[66,-14],[64,-14],[63,-20],[64,-23],[66,-23]],
    // Australia, New Zealand, New Guinea, Borneo, Sumatra, Madagascar, Japan, Britain
    [[-11,142],[-17,141],[-15,136],[-12,136],[-12,131],[-15,129],[-14,126],[-17,122],[-20,119],[-22,114],[-26,113],[-31,115],[-34,115],[-35,118],[-32,126],[-32,133],[-35,136],[-35,138],[-38,140],[-38,146],[-37,150],[-33,152],[-28,153],[-24,152],[-19,147],[-15,145],[-11,142]],
    [[-35,173],[-38,178],[-41,175],[-46,170],[-44,168],[-40,173],[-35,173]],
    [[-1,131],[-3,141],[-8,147],[-10,150],[-8,143],[-6,138],[-4,133],[-1,131]],
    [[7,117],[1,119],[-4,116],[-3,111],[1,109],[4,113],[7,117]],
    [[5,95],[-1,101],[-6,105],[-4,102],[1,98],[5,95]],
    [[-12,49],[-16,50],[-25,47],[-25,44],[-21,43],[-16,44],[-12,49]],
    [[45,142],[43,145],[41,141],[38,141],[35,140],[34,136],[33,130],[35,133],[37,137],[39,140],[41,140],[45,142]],
    [[58,-5],[58,-3],[55,-1.5],[53,0],[51,1],[50,-5],[52,-4],[54,-3],[55,-5],[58,-5]],
    // Antarctica
    [[-63,-58],[-66,-62],[-70,-75],[-72,-100],[-74,-130],[-77,-160],[-78,-180],[-90,-180],[-90,180],[-78,180],[-72,170],[-68,150],[-66,120],[-66,90],[-67,60],[-69,30],[-70,0],[-72,-15],[-75,-30],[-77,-45],[-72,-60],[-63,-58]],
  ];
  G.land = () => {
    if (G._land) return G._land;
    const W = 1024, H = 512, c = document.createElement('canvas'); c.width = W; c.height = H;
    const g = c.getContext('2d');
    g.fillStyle = '#000'; g.fillRect(0, 0, W, H); g.fillStyle = '#fff';
    const polys = T.astro.data().land.filter(l => l.length >= 3).concat(EXTRA);
    for (const l of polys) {
      // longitude without a seam at +-180 (drawn three times: -360, 0, +360)
      const pts = []; let prev = null;
      for (const q of l) { let lo = q[1]; if (prev != null) { while (lo - prev > 180) lo -= 360; while (prev - lo > 180) lo += 360; } pts.push([q[0], lo]); prev = lo; }
      for (const off of [-360, 0, 360]) {
        g.beginPath(); pts.forEach((q, i) => { const x = (q[1] + off + 180) / 360 * W, y = (90 - q[0]) / 180 * H; i ? g.lineTo(x, y) : g.moveTo(x, y); }); g.closePath(); g.fill();
      }
    }
    // soft coast: shader thresholds a blurred mask + noise, so the coast looks alive, not a polyline
    const b = document.createElement('canvas'); b.width = W; b.height = H; const bg = b.getContext('2d');
    bg.filter = 'blur(3px)'; bg.drawImage(c, 0, 0);
    return (G._land = b);
  };

  // ---------- EARTH ----------
  const GLOBE = FRAG + T.GL.NOISE + `
  uniform float t, l0, b0; uniform vec3 sun; uniform sampler2D land;
  const float PI=3.14159265;
  void main(){
    vec2 q=(gl_FragCoord.xy/res*2.-1.)*1.22; float r=length(q);
    if(r>1.){
      float d=r-1., s=dot(normalize(q),normalize(sun.xy+1e-4));
      float day=smoothstep(-.6,.6,s+sun.z*.4);
      float a=(exp(-d*16.)*(.25+.75*day)+exp(-d*60.)*.5*day)*smoothstep(.22,.12,d);
      vec3 c=mix(vec3(.10,.45,.75),vec3(.25,.9,1.),day)*a; gl_FragColor=vec4(c,clamp(a,0.,1.)); return;
    }
    vec3 n=vec3(q,sqrt(1.-r*r));
    float cb=cos(b0), sb=sin(b0);
    float c=cb*n.y+sb*n.z, a=-sb*n.y+cb*n.z, b=n.x;
    float lat=asin(clamp(c,-1.,1.)), lon=atan(b,a)+l0;
    vec2 uv=vec2(fract(lon/(2.*PI)+.5), .5-lat/PI);
    float m0=texture2D(land,uv).r;
    float det=fbm(uv*vec2(48.,24.));
    float m=smoothstep(.42,.58,m0+(det-.5)*.32);
    float lit=dot(n,normalize(sun));
    float day=smoothstep(-.10,.14,lit);
    float term=exp(-abs(lit)*22.);
    float limb=.55+.45*n.z;
    float cl=smoothstep(.55,.85,fbm(uv*vec2(14.,9.)+vec2(t*.004,0.))+.08*sin(lat*3.));   // clouds
    vec3 col; float al=smoothstep(1.,.992,r);
    vec3 ocean=mix(vec3(.01,.05,.09),vec3(.02,.14,.22),day);
    vec3 grd=mix(vec3(.03,.10,.12),mix(vec3(.08,.32,.36),vec3(.30,.70,.72),det),day);
    col=mix(ocean,grd,m)*limb;
    float spec=pow(max(dot(reflect(-normalize(sun),n),vec3(0,0,1)),0.),36.)*(1.-m)*day;
    col+=vec3(.55,.9,1.)*spec*.7;
    // night-side lights: land, large patches + small dots
    vec2 cell=floor(uv*vec2(900.,450.)); float h=hash(cell);
    float city=step(.93,h)*smoothstep(.55,.8,fbm(uv*vec2(60.,30.)+3.))*m;
    col+=vec3(.55,.95,1.)*city*(1.-day)*(.6+.4*sin(t*2.+h*40.));
    col+=vec3(.25,.75,.85)*smoothstep(.62,.9,fbm(uv*vec2(30.,15.)+7.))*m*(1.-day)*.18;
    col+=vec3(.20,.75,.95)*term*.35;                       // terminator glow
    col=mix(col,vec3(.55,.75,.85)*(.25+.75*day),cl*.45);
    col+=vec3(.15,.6,.9)*pow(1.-n.z,3.)*(.3+.7*day);       // atmosphere at the limb
    gl_FragColor=vec4(col*al,al);
  }`;
  G.globe = (g, cx, cy, R, l0, b0, sun, t) => {
    if (!G.on()) return false;
    const S2 = R * 1.22, land = GL.tex('gB_land', G._landUp ? null : G.land()); G._landUp = 1;
    return run(g, cx - S2, cy - S2, S2 * 2, S2 * 2, 0.8, 'globe', GLOBE, { t, l0, b0, sun, land }, [0, 0, 0, 0]);
  };

  // ---------- SKY: dome with star field and Milky Way (real stars and planets are 2D on top) ----------
  const SKY = FRAG + T.GL.NOISE + `
  uniform float t, rot, lat, lst, sunAlt, sunAz, night, day;
  const float PI=3.14159265, D2R=.0174533;
  void main(){
    vec2 p=gl_FragCoord.xy/res*2.-1.; float r=length(p);
    if(r>1.){ gl_FragColor=vec4(0.); return; }
    float az=atan(-p.x,p.y)+rot, alt=PI*.5-2.*atan(r);
    float sl=sin(lat), cl=cos(lat);
    float sd=sin(alt)*sl+cos(alt)*cl*cos(az), dec=asin(clamp(sd,-1.,1.));
    float ha=atan(-sin(az)*cos(alt), sin(alt)*cl-cos(alt)*sl*cos(az)), ra=lst-ha;
    vec3 dir=vec3(cos(dec)*cos(ra),cos(dec)*sin(ra),sin(dec));
    // galaxy: latitude b and closeness to the Galactic center (Sagittarius)
    float gp=27.128*D2R, gr=192.859*D2R, cr=266.405*D2R, cd=-28.936*D2R;
    float sb=sin(dec)*sin(gp)+cos(dec)*cos(gp)*cos(ra-gr);
    float cgc=sin(dec)*sin(cd)+cos(dec)*cos(cd)*cos(ra-cr);
    float bb=asin(clamp(sb,-1.,1.));
    float f=fbm3(dir*5.), f2=fbm3(dir*14.+3.);
    float band=exp(-pow(bb/(.16+.06*f),2.))*(.35+.65*smoothstep(-.6,1.,cgc))*(.5+.9*f);
    float rift=exp(-pow((bb+.02)/.035,2.))*smoothstep(.3,.9,cgc)*smoothstep(.4,.7,f2);
    band=max(0.,band-rift*.55);
    // background stars (faint, twinkling)
    vec2 sp=vec2(ra*cos(dec),dec)*58.; vec2 id=floor(sp), fr=fract(sp)-.5;
    float h=hash(id), h2=hash(id+7.3);
    vec2 off=vec2(h,h2)-.5; float sd2=length(fr-off*.6);
    float star=step(.82,h)*smoothstep(.09,.0,sd2)*(.5+.5*sin(t*(1.5+h2*3.)+h*30.))*(h-.82)*5.;
    float ext=smoothstep(0.,.25,alt);                       // fades near the horizon
    float tw=smoothstep(.2,.9,1.-r*r);
    vec3 sky0=mix(mix(vec3(.04,.12,.17),vec3(.06,.20,.28),day),vec3(.02,.05,.09),night);
    vec3 sky1=mix(mix(vec3(.02,.07,.11),vec3(.03,.10,.15),day),vec3(.01,.03,.06),night);
    vec3 col=mix(sky1,sky0,r*r);
    // twilight: glow on the Sun side
    float da=abs(mod(az-sunAz+PI,2.*PI)-PI);
    float tw2=clamp(1.-abs(sunAlt*57.3+5.)/13.,0.,1.);
    col+=vec3(.15,.55,.75)*tw2*exp(-da*1.4)*smoothstep(.2,1.,r)*.55;
    col+=vec3(.35,.55,.75)*band*.42*night*ext + vec3(.6,.75,.85)*pow(band,3.)*.25*night*ext;
    col+=vec3(.75,.92,1.)*star*night*ext;
    gl_FragColor=vec4(col,1.);
  }`;
  G.sky = (g, cx, cy, R, o) => {
    if (!G.on()) return false;
    return run(g, cx - R, cy - R, R * 2, R * 2, 0.7, 'sky', SKY, Object.assign({}, o), [0, 0, 0, 0]);
  };

  // ---------- TESSERACT: 32 edges as glowing tubes (distance to segments in the shader) ----------
  const TESS = FRAG + T.GL.NOISE + `
  uniform float u; uniform vec4 A[32]; uniform vec4 B[32];
  float seg(vec2 p, vec2 a, vec2 b){ vec2 pa=p-a, ba=b-a; float h=clamp(dot(pa,ba)/max(dot(ba,ba),1e-3),0.,1.); return length(pa-ba*h); }
  void main(){
    vec2 p=fragCss(); vec3 col=vec3(0.);
    for(int i=0;i<32;i++){
      float d=seg(p,A[i].xy,B[i].xy), v=A[i].z;
      float wc=u*(.08+.10*v);
      vec3 c=mix(vec3(.10,.45,.60),vec3(.75,.97,1.),v);
      col+=c*(smoothstep(wc,0.,d)*1.2 + exp(-d/(u*.9))*.10*(.4+v) + .9/(1.+pow(d/(u*.35),2.))*.05);
    }
    col=1.-exp(-col*1.3); float a=max(col.r,max(col.g,col.b));
    gl_FragColor=vec4(col,a);
  }`;
  const tA = new Float32Array(128), tB = new Float32Array(128);
  G.tess = (g, w, h, P, u) => {
    if (!G.on()) return false;
    let k = 0;
    for (let i = 0; i < 16; i++) for (let b = 0; b < 4; b++) {
      const j = i ^ (1 << b); if (j < i) continue;
      const v = T.clamp(0.45 + (P[i][2] + P[j][2]) / 2 * 0.35);
      tA.set([P[i][0], P[i][1], v, 0], k * 4); tB.set([P[j][0], P[j][1], v, 0], k * 4); k++;
    }
    return run(g, 0, 0, w, h, 0.6, 'tess', TESS, { u, A: tA, B: tB }, [0, 0, 0, 0]);
  };

  // ---------- TORUS: ray tracing, grid of dots on the surface, fresnel and reflection ----------
  const TORUS = FRAG + T.GL.NOISE + `
  uniform float Aa, Bb, K1, K2; uniform vec2 cen; uniform float t;
  float sdT(vec3 p){ vec2 q=vec2(length(p.xz)-2.1,p.y); return length(q)-1.; }
  mat3 rx(float a){float c=cos(a),s=sin(a);return mat3(1,0,0,0,c,s,0,-s,c);}
  mat3 rz(float a){float c=cos(a),s=sin(a);return mat3(c,s,0,-s,c,0,0,0,1);}
  void main(){
    vec2 p=fragCss(); vec2 d2=(p-cen)/K1; d2.y=-d2.y;
    vec3 ro=vec3(0.), rd=normalize(vec3(d2,1.));
    mat3 M=rz(Bb)*rx(Aa), Mi=rx(-Aa)*rz(-Bb);     // world -> torus body
    vec3 c0=vec3(0.,0.,K2);
    float tt=K2-3.4, md=9.;
    vec3 q; bool hit=false;
    for(int i=0;i<80;i++){
      q=Mi*(ro+rd*tt-c0);
      float d=sdT(q); md=min(md,d);
      if(d<.002){hit=true;break;}
      tt+=d*.9; if(tt>K2+3.6)break;
    }
    if(!hit){
      float g=exp(-md*5.)*.22; vec3 c=vec3(.15,.6,.75)*g; gl_FragColor=vec4(c,g); return;
    }
    vec2 e=vec2(.002,0.);
    vec3 n=normalize(vec3(sdT(q+e.xyy)-sdT(q-e.xyy),sdT(q+e.yxy)-sdT(q-e.yxy),sdT(q+e.yyx)-sdT(q-e.yyx)));
    vec3 nw=M*n;                                  // normal in world space
    vec3 L=normalize(vec3(0.,.7071,-.7071));
    float lam=max(0.,dot(nw,L)), fres=pow(1.-max(0.,dot(nw,-rd)),3.);
    float th=atan(q.y,length(q.xz)-2.1), ph=atan(q.z,q.x);
    vec2 g=vec2(ph*120./6.2832+th*.95, th*30./6.2832);   // same 120×30 dots
    vec2 f=fract(g)-.5; float dot0=smoothstep(.36,.14,length(f));
    float depth=clamp((K2+3.2-tt)/6.4,0.,1.);
    vec3 base=mix(vec3(.02,.08,.11),vec3(.05,.22,.28),lam);
    vec3 r=reflect(rd,nw); float env=smoothstep(.0,.08,r.y)*.25+exp(-abs(r.y)*18.)*.6;   // "horizon" in the reflection
    vec3 hot=mix(vec3(.15,.55,.7),vec3(.85,1.,1.),lam*lam);
    vec3 col=base+vec3(.2,.75,.9)*env*.35+hot*dot0*(.25+1.2*lam)*(.4+.6*depth)+vec3(.25,.85,1.)*fres*.8;
    gl_FragColor=vec4(col,1.);
  }`;
  G.torus = (g, w, h, o) => {
    if (!G.on()) return false;
    return run(g, 0, 0, w, h, 0.7, 'torus', TORUS, Object.assign({}, o), [0, 0, 0, 0]);
  };
  return G;
})();
