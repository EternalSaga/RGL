--!role descriptor vfx
return {
    format = 1,
    id = "ice_spike",
    mode = "oneshot",
    duration = 1.0,
    markers = {
        release = 0.2,
        hit = 0.5,
        ["end"] = 1.0,
    },
    budget = {
        maxParticles = 1200,
    },
    events = {
        hit = {
            kind = "light_flash",
            space = "target",
            offset = {
                0.0,
                0.9,
                0.0,
            },
            color = {
                0.55,
                0.8,
                1.0,
            },
            intensity = 6.5,
            range = 5.0,
            duration = 0.16,
        },
    },
    emitters = {
        {
            id = "frost_gather",
            space = "target",
            shape = "billboard",
            material = "frost_mist",
            blend = "alpha",
            soft = true,
            emit = {
                rate = {
                    {
                        t = 0.0,
                        v = 45.0,
                    },
                    {
                        t = 0.05,
                        v = 65.0,
                    },
                    {
                        t = 0.14,
                        v = 100.0,
                    },
                    {
                        t = 0.19,
                        v = 55.0,
                    },
                    {
                        t = 0.2,
                        v = 0.0,
                    },
                    {
                        t = 1.0,
                        v = 0.0,
                    },
                },
            },
            lifetime = 0.25,
            speed = 0.2,
            spread = {
                angle = 20.0,
                radius = 0.5,
                direction = {
                    0.0,
                    1.0,
                    0.0,
                },
            },
            gravity = {
                0.0,
                0.05,
                0.0,
            },
            drag = 0.3,
            overLife = {
                size = {
                    {
                        t = 0.0,
                        v = 0.14,
                    },
                    {
                        t = 0.3,
                        v = 0.24,
                    },
                    {
                        t = 1.0,
                        v = 0.36,
                    },
                },
                color = {
                    {
                        t = 0.0,
                        v = {
                            0.62,
                            0.82,
                            1.0,
                            0.0,
                        },
                    },
                    {
                        t = 0.2,
                        v = {
                            0.68,
                            0.86,
                            1.0,
                            0.34,
                        },
                    },
                    {
                        t = 0.65,
                        v = {
                            0.56,
                            0.78,
                            0.98,
                            0.26,
                        },
                    },
                    {
                        t = 1.0,
                        v = {
                            0.44,
                            0.66,
                            0.95,
                            0.0,
                        },
                    },
                },
                spin = {
                    {
                        t = 0.0,
                        v = 60.0,
                    },
                    {
                        t = 1.0,
                        v = 140.0,
                    },
                },
            },
            track = {
                {
                    t = 0.0,
                    pos = {
                        0.0,
                        0.08,
                        0.0,
                    },
                    rot = {
                        0.0,
                        0.0,
                        0.0,
                        1.0,
                    },
                    scale = {
                        1.0,
                        1.0,
                        1.0,
                    },
                },
            },
        },
        {
            id = "ice_shards",
            space = "target",
            shape = "mesh",
            mesh = "proc:shard",
            material = "ice_crystal",
            blend = "alpha",
            soft = false,
            bursts = {
                {
                    at = "release",
                    count = 24,
                },
            },
            lifetime = 0.3,
            speed = 5.6,
            spread = {
                angle = 13.0,
                radius = 0.15,
                direction = {
                    0.0,
                    1.0,
                    0.0,
                },
            },
            gravity = {
                0.0,
                -8.0,
                0.0,
            },
            drag = 0.0,
            overLife = {
                size = {
                    {
                        t = 0.0,
                        v = 0.1,
                    },
                    {
                        t = 0.14,
                        v = 0.26,
                    },
                    {
                        t = 0.5,
                        v = 0.36,
                    },
                    {
                        t = 0.85,
                        v = 0.34,
                    },
                    {
                        t = 1.0,
                        v = 0.24,
                    },
                },
                color = {
                    {
                        t = 0.0,
                        v = {
                            0.72,
                            0.9,
                            1.0,
                            0.0,
                        },
                    },
                    {
                        t = 0.1,
                        v = {
                            0.86,
                            0.96,
                            1.0,
                            0.95,
                        },
                    },
                    {
                        t = 0.55,
                        v = {
                            0.55,
                            0.82,
                            1.0,
                            0.9,
                        },
                    },
                    {
                        t = 0.9,
                        v = {
                            0.38,
                            0.68,
                            1.0,
                            0.55,
                        },
                    },
                    {
                        t = 1.0,
                        v = {
                            0.3,
                            0.55,
                            0.95,
                            0.0,
                        },
                    },
                },
                spin = {
                    {
                        t = 0.0,
                        v = 120.0,
                    },
                    {
                        t = 0.5,
                        v = 260.0,
                    },
                    {
                        t = 1.0,
                        v = 180.0,
                    },
                },
            },
            track = {
                {
                    t = 0.0,
                    pos = {
                        0.0,
                        0.02,
                        0.0,
                    },
                    rot = {
                        0.0,
                        0.0,
                        0.0,
                        1.0,
                    },
                    scale = {
                        1.0,
                        1.0,
                        1.0,
                    },
                },
            },
        },
        {
            id = "shatter_shards",
            space = "target",
            shape = "mesh",
            mesh = "proc:shard",
            material = "ice_crystal",
            blend = "alpha",
            soft = false,
            bursts = {
                {
                    at = "hit",
                    count = 80,
                },
            },
            lifetime = 0.35,
            speed = 2.5,
            spread = {
                angle = 180.0,
                radius = 0.2,
            },
            gravity = {
                0.0,
                -5.0,
                0.0,
            },
            drag = 0.8,
            overLife = {
                size = {
                    {
                        t = 0.0,
                        v = 0.1,
                    },
                    {
                        t = 0.08,
                        v = 0.16,
                    },
                    {
                        t = 0.4,
                        v = 0.11,
                    },
                    {
                        t = 0.8,
                        v = 0.055,
                    },
                    {
                        t = 1.0,
                        v = 0.015,
                    },
                },
                color = {
                    {
                        t = 0.0,
                        v = {
                            0.88,
                            0.97,
                            1.0,
                            1.0,
                        },
                    },
                    {
                        t = 0.2,
                        v = {
                            0.62,
                            0.86,
                            1.0,
                            0.95,
                        },
                    },
                    {
                        t = 0.6,
                        v = {
                            0.36,
                            0.68,
                            1.0,
                            0.75,
                        },
                    },
                    {
                        t = 1.0,
                        v = {
                            0.2,
                            0.45,
                            0.95,
                            0.0,
                        },
                    },
                },
                spin = {
                    {
                        t = 0.0,
                        v = 420.0,
                    },
                    {
                        t = 0.4,
                        v = 300.0,
                    },
                    {
                        t = 1.0,
                        v = 160.0,
                    },
                },
            },
            track = {
                {
                    t = 0.0,
                    pos = {
                        0.0,
                        0.9,
                        0.0,
                    },
                    rot = {
                        0.0,
                        0.0,
                        0.0,
                        1.0,
                    },
                    scale = {
                        1.0,
                        1.0,
                        1.0,
                    },
                },
            },
        },
        {
            id = "frost_burst",
            space = "target",
            shape = "billboard",
            material = "frost_mist",
            blend = "alpha",
            soft = true,
            bursts = {
                {
                    at = "hit",
                    count = 50,
                },
            },
            lifetime = 0.4,
            speed = 1.4,
            spread = {
                angle = 180.0,
                radius = 0.2,
            },
            gravity = {
                0.0,
                0.25,
                0.0,
            },
            drag = 1.5,
            overLife = {
                size = {
                    {
                        t = 0.0,
                        v = 0.2,
                    },
                    {
                        t = 0.18,
                        v = 0.38,
                    },
                    {
                        t = 0.6,
                        v = 0.62,
                    },
                    {
                        t = 1.0,
                        v = 0.72,
                    },
                },
                color = {
                    {
                        t = 0.0,
                        v = {
                            0.78,
                            0.92,
                            1.0,
                            0.0,
                        },
                    },
                    {
                        t = 0.08,
                        v = {
                            0.82,
                            0.94,
                            1.0,
                            0.55,
                        },
                    },
                    {
                        t = 0.35,
                        v = {
                            0.62,
                            0.82,
                            1.0,
                            0.38,
                        },
                    },
                    {
                        t = 0.75,
                        v = {
                            0.48,
                            0.7,
                            0.98,
                            0.16,
                        },
                    },
                    {
                        t = 1.0,
                        v = {
                            0.38,
                            0.58,
                            0.95,
                            0.0,
                        },
                    },
                },
                spin = {
                    {
                        t = 0.0,
                        v = 80.0,
                    },
                    {
                        t = 1.0,
                        v = 200.0,
                    },
                },
            },
            track = {
                {
                    t = 0.0,
                    pos = {
                        0.0,
                        0.88,
                        0.0,
                    },
                    rot = {
                        0.0,
                        0.0,
                        0.0,
                        1.0,
                    },
                    scale = {
                        1.0,
                        1.0,
                        1.0,
                    },
                },
            },
        },
        {
            id = "frost_mist",
            space = "target",
            shape = "billboard",
            material = "frost_mist",
            blend = "alpha",
            soft = true,
            emit = {
                rate = {
                    {
                        t = 0.0,
                        v = 0.0,
                    },
                    {
                        t = 0.5,
                        v = 0.0,
                    },
                    {
                        t = 0.52,
                        v = 70.0,
                    },
                    {
                        t = 0.6,
                        v = 62.0,
                    },
                    {
                        t = 0.8,
                        v = 30.0,
                    },
                    {
                        t = 0.95,
                        v = 10.0,
                    },
                    {
                        t = 1.0,
                        v = 0.0,
                    },
                },
            },
            lifetime = {
                {
                    t = 0.0,
                    v = 0.45,
                },
                {
                    t = 0.5,
                    v = 0.45,
                },
                {
                    t = 0.7,
                    v = 0.3,
                },
                {
                    t = 0.85,
                    v = 0.15,
                },
                {
                    t = 1.0,
                    v = 0.0,
                },
            },
            speed = 0.3,
            spread = {
                angle = 30.0,
                radius = 0.45,
                direction = {
                    0.0,
                    1.0,
                    0.0,
                },
            },
            gravity = {
                0.0,
                0.2,
                0.0,
            },
            drag = 0.6,
            overLife = {
                size = {
                    {
                        t = 0.0,
                        v = 0.24,
                    },
                    {
                        t = 0.25,
                        v = 0.42,
                    },
                    {
                        t = 0.65,
                        v = 0.64,
                    },
                    {
                        t = 1.0,
                        v = 0.72,
                    },
                },
                color = {
                    {
                        t = 0.0,
                        v = {
                            0.6,
                            0.8,
                            0.98,
                            0.0,
                        },
                    },
                    {
                        t = 0.18,
                        v = {
                            0.66,
                            0.84,
                            0.99,
                            0.32,
                        },
                    },
                    {
                        t = 0.6,
                        v = {
                            0.55,
                            0.76,
                            0.97,
                            0.22,
                        },
                    },
                    {
                        t = 1.0,
                        v = {
                            0.42,
                            0.65,
                            0.9,
                            0.0,
                        },
                    },
                },
                spin = {
                    {
                        t = 0.0,
                        v = 40.0,
                    },
                    {
                        t = 1.0,
                        v = 110.0,
                    },
                },
            },
            track = {
                {
                    t = 0.5,
                    pos = {
                        0.0,
                        0.4,
                        0.0,
                    },
                    rot = {
                        0.0,
                        0.0,
                        0.0,
                        1.0,
                    },
                    scale = {
                        1.0,
                        1.0,
                        1.0,
                    },
                },
                {
                    t = 1.0,
                    pos = {
                        0.0,
                        0.95,
                        0.0,
                    },
                    rot = {
                        0.0,
                        0.0,
                        0.0,
                        1.0,
                    },
                    scale = {
                        1.0,
                        1.0,
                        1.0,
                    },
                },
            },
        },
    },
}
