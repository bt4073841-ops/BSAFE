<?php
/** Alerts page (members only). */
$base = $basePath ?? '';
?>
<div class="wrap">
  <header class="portal-page-header">
  <h1>Alerts</h1>
  <p class="subtitle">Renewals, payment issues, security events, and maintenance notices</p>
  </header>
  <div id="noauth" class="msg msg-error hidden">Not signed in. <a href="<?= $base ?>/login" style="color:#fca5a5">Sign in</a> first.</div>
  <div id="authed" class="hidden">
    <div class="row mb-1" style="flex-wrap:wrap;gap:.5rem;align-items:center">
      <button type="button" id="markAllReadBtn" class="btn btn-outline btn-sm hidden">Mark all as read</button>
    </div>
    <div id="alertsList" class="text-muted">Loading...</div>
    <div id="alertsEmpty" class="text-muted hidden" style="margin-top:1rem">No alerts.</div>
    <div id="alertsMsg" class="msg hidden"></div>
  </div>
</div>
<?php
$GLOBALS['alerts_script'] = <<<'SCRIPT'
<script>
function escHtml(s){var d=document.createElement('div');d.textContent=s;return d.innerHTML;}
function setMsg(t,c){if(window.setMsg){window.setMsg(t,c);return;}var m=document.getElementById('alertsMsg');if(!m)return;m.textContent=t;m.className='msg msg-'+(c||'info');m.classList.remove('hidden');}
function escCssAttrVal(s){
  if(s==null||s===undefined) return '';
  return String(s).replace(/\\/g,'\\\\').replace(/"/g,'\\"');
}
async function load(){
  var noauth=document.getElementById('noauth');
  var authed=document.getElementById('authed');
  var j=await api('/api/account/me');
  if(j.error||j.unauthorized){
    if(noauth) noauth.classList.remove('hidden');
    if(authed) authed.classList.add('hidden');
    return;
  }
  if(noauth) noauth.classList.add('hidden');
  if(authed) authed.classList.remove('hidden');
  var r=await api('/api/alerts');
  var listEl=document.getElementById('alertsList');
  if(r.error){ if(listEl) listEl.innerHTML='Failed to load alerts.'; return; }
  var alerts=r.alerts||[];
  var emptyEl=document.getElementById('alertsEmpty');
  if(!listEl||!emptyEl) return;
  if(!alerts.length){
    listEl.innerHTML='';
    emptyEl.classList.remove('hidden');
    return;
  }
  emptyEl.classList.add('hidden');
  var typeLabels={renewal_near:'Renewal',attack:'Security',payment_failed:'Payment',maintenance:'Maintenance'};
  var h='<div class="alerts-list">';
  for(var i=0;i<alerts.length;i++){
    var a=alerts[i];
    var readCls=a.readAt?' alert-read':'';
    var typeLbl=typeLabels[a.type]||a.type;
    h+='<div class="card alert-item'+readCls+'" data-id="'+escHtml(a.id)+'">';
    h+='<div style="display:flex;justify-content:space-between;align-items:flex-start;gap:1rem">';
    h+='<div><span class="activity-badge" style="font-size:.75rem;margin-right:.5rem">'+escHtml(typeLbl)+'</span>';
    h+='<strong>'+escHtml(a.title)+'</strong></div>';
    h+='<div style="flex-shrink:0"><small class="text-muted">'+escHtml((window.bsafeFormatDate&&a.createdAt)?window.bsafeFormatDate(a.createdAt):(a.createdAt?String(a.createdAt).slice(0,19):''))+'</small>';
    if(!a.readAt) h+=' <button type="button" class="btn-outline btn-sm alert-mark-read" data-id="'+escHtml(a.id)+'">Mark read</button>';
    h+='</div></div>';
    if(a.message) h+='<p class="text-muted mt-1" style="margin-top:.5rem">'+escHtml(a.message)+'</p>';
    h+='</div>';
  }
  h+='</div>';
  listEl.innerHTML=h;
  document.querySelectorAll('.alert-mark-read').forEach(function(btn){
    btn.onclick=function(){ markRead(this.getAttribute('data-id')); };
  });
  var markAllBtn=document.getElementById('markAllReadBtn');
  if(markAllBtn){
    if((r.unreadAlerts||0)>0){ markAllBtn.classList.remove('hidden'); markAllBtn.onclick=markAllRead; }
    else{ markAllBtn.classList.add('hidden'); markAllBtn.onclick=null; }
  }
  if(typeof window.bsafeUpdateAlertsBadge==='function') window.bsafeUpdateAlertsBadge(r.unreadAlerts||0);
}
async function markAllRead(){
  var csrfEl=document.querySelector('meta[name="csrf-token"]');
  if(!csrfEl||!csrfEl.content){
    setMsg('Security token missing. Please refresh the page and try again.', 'error');
    return;
  }
  var btn=document.getElementById('markAllReadBtn');
  if(btn){ btn.disabled=true; btn.textContent='Marking...'; }
  var r=await api('/api/alerts/read-all','POST');
  if(r.status==='ok'){
    if(typeof window.bsafeUpdateAlertsBadge==='function') window.bsafeUpdateAlertsBadge(0);
    var m=document.getElementById('alertsMsg'); if(m){ m.classList.add('hidden'); m.textContent=''; }
    load();
  }else{
    var err=r.error||'Failed';
    if(r.httpStatus===403) err='Session expired or invalid. Please refresh the page and try again.';
    else if(r.httpStatus===401) err='Please sign in again.';
    setMsg(err, 'error');
  }
  if(btn){ btn.disabled=false; btn.textContent='Mark all as read'; }
}
async function markRead(id){
  var csrfEl=document.querySelector('meta[name="csrf-token"]');
  if(!csrfEl||!csrfEl.content){ setMsg('Security token missing. Please refresh the page and try again.', 'error'); return; }
  var r=await api('/api/alerts/'+encodeURIComponent(id)+'/read','POST');
  if(r.status==='ok'){
    var card=document.querySelector('.alert-item[data-id="'+escCssAttrVal(id)+'"]');
    if(card) card.remove();
    var remaining=document.querySelectorAll('.alert-item');
    if(!remaining.length){var emptyEl=document.getElementById('alertsEmpty');if(emptyEl)emptyEl.classList.remove('hidden');}
    var r2=await api('/api/alerts');
    if(r2.unreadAlerts!==undefined&&typeof window.bsafeUpdateAlertsBadge==='function') window.bsafeUpdateAlertsBadge(r2.unreadAlerts);
    var markAllBtn=document.getElementById('markAllReadBtn');
    if(markAllBtn){if((r2.unreadAlerts||0)>0)markAllBtn.classList.remove('hidden');else markAllBtn.classList.add('hidden');}
    var m=document.getElementById('alertsMsg'); if(m){ m.classList.add('hidden'); m.textContent=''; }
  }else{
    var err=r.error||'Failed';
    if(r.httpStatus===403) err='Session expired or invalid. Please refresh the page and try again.';
    else if(r.httpStatus===401) err='Please sign in again.';
    setMsg(err, 'error');
  }
}
load();
</script>
SCRIPT;
