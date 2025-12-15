import os, math, pandas as pd
import folium
from folium.plugins import HeatMap

# -----------------------------
# Load CSV
# -----------------------------
# ⚠️ Change this path to your actual file location
csv_path = r"C:\Users\YourName\Documents\xiao_logger_logs_new.csv"
df = pd.read_csv(csv_path)

# Expected columns: time_ms, ssid, rssi, auth, lat, lon
# Clean & filter
df["lat"] = pd.to_numeric(df["lat"], errors="coerce")
df["lon"] = pd.to_numeric(df["lon"], errors="coerce")
df["rssi"] = pd.to_numeric(df["rssi"], errors="coerce")

work = df.dropna(subset=["lat", "lon", "rssi", "ssid"]).copy()
work = work[
    work["lat"].between(-90, 90)
    & work["lon"].between(-180, 180)
    & work["rssi"].between(-120, 0)
]

if work.empty:
    print("⚠️ No valid rows found in CSV after filtering.")
    exit(1)

# -----------------------------
# Helper functions
# -----------------------------
def haversine_m(lat1, lon1, lat2, lon2):
    """Distance in meters between two lat/lon points."""
    R = 6371000.0
    phi1 = math.radians(lat1)
    phi2 = math.radians(lat2)
    dphi = math.radians(lat2 - lat1)
    dlambda = math.radians(lon2 - lon1)
    a = math.sin(dphi/2.0)**2 + math.cos(phi1)*math.cos(phi2)*math.sin(dlambda/2.0)**2
    return 2 * R * math.atan2(math.sqrt(a), math.sqrt(1 - a))

def weighted_centroid(points):
    """Compute weighted centroid from (lat, lon, rssi) points."""
    if not points:
        return None, None, None
    ws, lats, lons = [], [], []
    for la, lo, rssi in points:
        w = 10 ** (float(rssi)/10.0)  # linearized from dBm
        if w <= 0:
            continue
        ws.append(w); lats.append(la); lons.append(lo)
    if not ws:
        return None, None, None
    W = sum(ws)
    clat = sum(w*la for w, la in zip(ws, lats)) / W
    clon = sum(w*lo for w, lo in zip(ws, lons)) / W
    wrms = math.sqrt(sum(w*(haversine_m(clat,clon,la,lo)**2) for w, la, lo in zip(ws, lats, lons)) / W)
    return clat, clon, wrms

def cluster_points(points, threshold_m=60.0):
    """Simple greedy clustering by proximity."""
    clusters = []
    for la, lo, rssi in points:
        placed = False
        for c in clusters:
            cla, clo = c["centroid"]
            d = haversine_m(la, lo, cla, clo)
            if d <= threshold_m:
                c["pts"].append((la, lo, rssi))
                n = len(c["pts"])
                c["centroid"] = ((cla*(n-1)+la)/n, (clo*(n-1)+lo)/n)
                placed = True
                break
        if not placed:
            clusters.append({"pts": [(la, lo, rssi)], "centroid": (la, lo)})
    return clusters

# -----------------------------
# Prepare heatmap data
# -----------------------------
rssi_vals = work["rssi"]
rmin, rmax = rssi_vals.min(), rssi_vals.max()
den = (rmax - rmin) if (rmax > rmin) else 1.0
intensity = (rssi_vals - rmin) / den
heat_data = list(zip(work["lat"].astype(float), work["lon"].astype(float), intensity))

# -----------------------------
# Estimate APs per SSID
# -----------------------------
ap_rows = []
for ssid, g in work.groupby("ssid"):
    pts = list(zip(g["lat"].astype(float), g["lon"].astype(float), g["rssi"].astype(float)))
    clusters = cluster_points(pts, threshold_m=60.0)
    for idx, cl in enumerate(clusters, start=1):
        if len(cl["pts"]) < 3:
            continue  # need minimum samples
        la, lo, wrms = weighted_centroid(cl["pts"])
        if la is None:
            continue
        mean_rssi = sum(p[2] for p in cl["pts"]) / len(cl["pts"])
        ap_rows.append({
            "ssid": ssid,
            "cluster_id": idx,
            "samples": len(cl["pts"]),
            "mean_rssi_dbm": round(mean_rssi, 1),
            "est_lat": la,
            "est_lon": lo,
            "spread_wrms_m": round(wrms, 1)
        })

ap_df = pd.DataFrame(ap_rows).sort_values(["ssid", "samples", "mean_rssi_dbm"], ascending=[True, False, False])

# -----------------------------
# Build map (Satellite + Heat + AP markers)
# -----------------------------
center_lat = work["lat"].mean()
center_lon = work["lon"].mean()

m = folium.Map(location=[center_lat, center_lon], zoom_start=16, control_scale=True, tiles=None)

# Satellite imagery (Esri)
folium.TileLayer(
    tiles="https://server.arcgisonline.com/ArcGIS/rest/services/World_Imagery/MapServer/tile/{z}/{y}/{x}",
    attr="Tiles © Esri",
    name="Satellite (Esri)",
    overlay=False
).add_to(m)

# Add OpenStreetMap toggle
folium.TileLayer("OpenStreetMap", name="OpenStreetMap").add_to(m)

# Heat layer for signal strength
HeatMap(heat_data, name="Wi-Fi Signal Heat", radius=14, blur=18, min_opacity=0.4, max_zoom=19).add_to(m)

# Add AP markers
if not ap_df.empty:
    for _, row in ap_df.iterrows():
        popup_html = f"""
        <b>SSID:</b> {row['ssid']}<br>
        <b>Cluster:</b> {row['cluster_id']}<br>
        <b>Samples:</b> {row['samples']}<br>
        <b>Mean RSSI:</b> {row['mean_rssi_dbm']} dBm<br>
        <b>Spread (WRMS):</b> {row['spread_wrms_m']} m
        """
        folium.CircleMarker(
            location=[row["est_lat"], row["est_lon"]],
            radius=6,
            fill=True,
            fill_opacity=0.85,
            popup=folium.Popup(popup_html, max_width=320),
            tooltip=f"{row['ssid']} (#{row['cluster_id']})"
        ).add_to(m)

folium.LayerControl(collapsed=False).add_to(m)

# -----------------------------
# Save results
# -----------------------------
map_path = "wifi_heatmap.html"
m.save(map_path)

ap_csv_path = "estimated_ap_locations_by_ssid.csv"
ap_df.to_csv(ap_csv_path, index=False)

print("✅ Done!")
print(f"Map saved to: {os.path.abspath(map_path)}")
print(f"AP estimates saved to: {os.path.abspath(ap_csv_path)}")
print(f"Processed samples: {len(work)} | Estimated APs: {len(ap_df)}")
