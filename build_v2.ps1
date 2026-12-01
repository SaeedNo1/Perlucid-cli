# 生成 v2 单行注入 JS（修正转义：{{→{、每个 \ → JS 源码 \\）
function L($s) {
  $s = $s.Replace('{{','{').Replace('}}','}')
  $s -replace '\\','\\'
}

$W = "\left(W_{x}\left(0,d_{n},0\right),W_{y}\left(0,d_{n},0\right)\right)"

# ---- 1. 删除红团透镜弧 ----
$remove = @('eSm0','eSm1','eSm2','eSm3','eSm4','eSm5','eSp0','eSp1','eSp2','eSp3','eSp4','eSp5')
$part1 = "['" + ($remove -join "','") + "'].forEach(function(id){Calc.removeExpression(id)});"

# ---- 2. 恢复星芒（加宽 vsp0-7）----
$vsp = @()
function RectPoly($dx, $dy, $op, $id) {
  $l = "\operatorname{polygon}\left($W+\left($dx,$dy\right),$W+\left(-$dx,$dy\right),$W+\left(-$dx,-$dy\right),$W+\left($dx,-$dy\right)\right)"
  "Calc.setExpression({id:'$id',latex:'" + (L $l) + "',fillOpacity:'$op'});"
}
function RectPolyV($dy, $dx, $op, $id) { RectPoly $dx $dy $op $id }
$vsp += RectPoly  '1.9'  '0.100' '0.16' 'vsp0'   # 水平长芒
$vsp += RectPoly  '0.100' '1.6'  '0.16' 'vsp1'   # 竖直长芒
$vsp += RectPoly  '0.60' '0.60'  '0.10' 'vsp2'   # 对角
$vsp += RectPoly  '0.60' '-0.60' '0.10' 'vsp3'   # 反对角
$vsp += RectPoly  '1.15' '0.060' '0.34' 'vsp4'   # 中央亮横
$vsp += RectPoly  '0.060' '1.0'  '0.34' 'vsp5'   # 中央亮竖
$vsp += RectPoly  '0.39' '0.39'  '0.22' 'vsp6'
$vsp += RectPoly  '0.39' '-0.39' '0.22' 'vsp7'
$part2 = $vsp -join ''

# ---- 3. 星点缩小 ----
$part3 = "Calc.setExpressions([{id:'estar',pointSize:'4',pointOpacity:'0.85'},{id:'estar2',pointSize:'2.5',pointOpacity:'0.95'}]);"

# ---- 4. 行星 ----
$C = "P_{c}"
$pl = @()
$pl += "Calc.setExpression({id:'p0',latex:'" + (L "P_{c}=\left(W_{x}\left(0,d_{n},0\right)-5.2,W_{y}\left(0,d_{n},0\right)+1.3\right)") + "'});"
function Circ($r, $color, $fo, $id) {
  $l = "\operatorname{polygon}\left($C+\left($r\cos\left(t\right),$r\sin\left(t\right)\right)\operatorname{for}t=\frac{\left[1...96\right]}{96}\tau\right)"
  "Calc.setExpression({id:'$id',latex:'" + (L $l) + "',color:'$color',fillOpacity:'$fo',lineOpacity:'0'});"
}
$pl += Circ '3.40' '#2b5266' '1'    'pl0'   # 行星体
$pl += Circ '3.62' '#8fd8ff' '0.12' 'pl1'   # 大气外晕
$pl += Circ '3.85' '#8fd8ff' '0.06' 'pl2'
$pl += Circ '2.55' '#142e40' '0.50' 'pl3'   # 内核深色
function Band($k, $h, $xw, $lift, $op, $id) {
  $l = "\operatorname{polygon}\left($C+\left(-$xw,$($k-$h)\right),$C+\left(-0.5\cdot$xw,$($k-$h+$lift)\right),$C+\left(0.5\cdot$xw,$($k-$h+$lift)\right),$C+\left($xw,$($k-$h)\right),$C+\left($xw,$($k+$h)\right),$C+\left(0.5\cdot$xw,$($k+$h+$lift)\right),$C+\left(-0.5\cdot$xw,$($k+$h+$lift)\right),$C+\left(-$xw,$($k+$h)\right)\right)"
  "Calc.setExpression({id:'$id',latex:'" + (L $l) + "',color:'#e8f2f8',fillOpacity:'$op',lineOpacity:'0'});"
}
$pl += Band '1.9'  '0.26' '2.55' '0.10' '0.28' 'pl4'
$pl += Band '0.7'  '0.32' '3.15' '0.12' '0.20' 'pl5'
$pl += Band '-0.5' '0.28' '3.18' '0.10' '0.26' 'pl6'
$pl += Band '-1.7' '0.22' '2.80' '0.09' '0.18' 'pl7'
# 右侧受光亮弧
$pl += "Calc.setExpression({id:'pl8',latex:'" + (L "\operatorname{polygon}\left($C+\left(3.40\cos\left(t\right),3.40\sin\left(t\right)\right)\operatorname{for}t=\left[\frac{-7}{36}...\frac{7}{36}\right]\tau,$C+\left(3.26\cos\left(t\right),3.26\sin\left(t\right)\right)\operatorname{for}t=\left[\frac{7}{36}...\frac{-7}{36}\right]\tau\right)") + "',color:'#dff2ff',fillOpacity:'0.30',lineOpacity:'0'});"
# 左侧暗环月牙
$pl += "Calc.setExpression({id:'pl9',latex:'" + (L "\operatorname{polygon}\left($C+\left(3.40\cos\left(t\right),3.40\sin\left(t\right)\right)\operatorname{for}t=\left[\frac{10}{36}...\frac{26}{36}\right]\tau,$C+\left(3.02\cos\left(t\right),3.02\sin\left(t\right)\right)\operatorname{for}t=\left[\frac{26}{36}...\frac{10}{36}\right]\tau\right)") + "',color:'#0a1522',fillOpacity:'0.45',lineOpacity:'0'});"
$part4 = $pl -join ''

$js = $part1 + $part2 + $part3 + $part4 + "copy('P2 DONE count=' + Calc.getExpressions().length)"
[IO.File]::WriteAllText("c:\Users\baike\Documents\EasyGUI-cli\inject_v2_oneline.js", $js, (New-Object Text.UTF8Encoding $false))
"chars=$($js.Length)"
$c = $js
"head: " + $c.Substring(80, 200)
"tail: " + $c.Substring($c.Length - 120)
