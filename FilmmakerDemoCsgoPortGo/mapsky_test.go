package main

import "testing"

func TestDecodeMapSkyCanonicalizesWorkshopPaths(t *testing.T) {
	sky, err := decodeMapSky([]byte(`{
		"World": "maps\\prefabs\\sky",
		"Surface": {"Material": "materials/skybox/sky.vmat"},
		"SkyboxSurface": {"Material": "materials\\skybox\\sky.vmat"},
		"Brushes": [{"Model": "maps\\de_mirage_rain\\entities\\unnamed_63.vmdl"}]
	}`))
	if err != nil {
		t.Fatal(err)
	}
	if sky.World != "maps/prefabs/sky" || sky.Surface.Material != "materials/skybox/sky.vmat" ||
		sky.SkyboxSurface.Material != sky.Surface.Material || sky.Brushes[0].Model != "maps/de_mirage_rain/entities/unnamed_63.vmdl" {
		t.Fatalf("unexpected canonical paths: %+v", sky)
	}
	if _, err := resourceManifest([]string{sky.Surface.Material, sky.Brushes[0].Model}); err != nil {
		t.Fatal(err)
	}
}
